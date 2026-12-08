/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/memory.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <random>

#if XE_PLATFORM_MAC
#include <sys/mman.h>
#endif

#include "third_party/fmt/include/fmt/format.h"
#include "xenia/base/assert.h"
#include "xenia/base/byte_stream.h"
#include "xenia/base/clock.h"
#include "xenia/base/cvar.h"
#include "xenia/base/exception_handler.h"
#include "xenia/base/logging.h"
#include "xenia/base/math.h"
#include "xenia/base/threading.h"

#include "xenia/cpu/mmio_handler.h"

// TODO(benvanik): move xbox.h out
#include "xenia/xbox.h"

DEFINE_bool(protect_zero, true, "Protect the zero page from reads and writes.",
            "Memory");
DEFINE_bool(emit_inline_mmio_checks, false,
            "Emit inline MMIO range checks for all I32 loads/stores instead "
            "of relying on exception-based MMIO detection.",
            "CPU");
DEFINE_bool(emit_mmio_aware_stores_for_recorded_exception_addresses, true,
            "Uses info gathered via record_mmio_access_exceptions to emit "
            "special stores that are faster than trapping the exception",
            "CPU");
DEFINE_bool(record_mmio_access_exceptions, true,
            "For guest addresses records whether we caught any mmio accesses "
            "for them. This info can then be used on a subsequent run to "
            "instruct the recompiler to emit checks",
            "CPU");
DEFINE_bool(protect_on_release, false,
            "Protect released memory to prevent accesses.", "Memory");
DEFINE_bool(scribble_heap, false,
            "Scribble specific or random value into all allocated heap memory.",
            "Memory");
DEFINE_int32(scribble_heap_value, 0,
             "Value used to fill all allocated heap memory. 0 - Random value. "
             "Valid range: [1-255]",
             "Memory");
DEFINE_uint32(mmap_address_high,8,
              "1-124",
              "Memory");
// hakuX-Boosted: the guest memory watches (boosted/notes/memory-watches.md).
// Every one of these defaults to the behaviour before it existed.
DEFINE_bool(memory_watch_log, false,
            "Log once a second what the guest memory watches cost: mprotect "
            "calls and pages, watches armed and lifted, faults taken and the "
            "time spent in the fault handler.",
            "Memory");
DEFINE_bool(memory_watch_bridge_runs, false,
            "When arming or lifting watches over a range, make one host call "
            "across pages that already have the wanted protection instead of "
            "one call per run of pages that need it.",
            "Memory");
DEFINE_uint32(memory_watch_arm_ahead_kb, 0,
              "When a watch has to be armed, arm the whole surrounding block "
              "of this many KB (a power of two, 4096 at most) in the same "
              "call, so later requests inside the block need no call. 0 arms "
              "only what was asked for.",
              "Memory");
DEFINE_uint32(memory_watch_arm_ahead_spurious_limit, 4,
              "With memory_watch_arm_ahead_kb: after this many faults on "
              "pages that were armed ahead and never asked for, stop arming "
              "ahead in that block of 64 host pages.",
              "Memory");
DEFINE_bool(memory_watch_lean_fault_handler, false,
            "On a fault inside guest memory, skip the search of the fibre "
            "stack registry (a mutex and a walk of every fibre stack) that "
            "the signal handler otherwise makes before anything else.",
            "Memory");
DEFINE_bool(memory_watch_uffd, false,
            "Keep write watches with userfaultfd write-protection instead of "
            "mprotect where the kernel and Android allow it (falls back to "
            "mprotect, with a log line, where they do not).",
            "Memory");
namespace xe {
uint32_t get_page_count(uint32_t value, uint32_t page_size) {
  return xe::round_up(value, page_size) / page_size;
}

/**
 * Memory map:
 * 0x00000000 - 0x3FFFFFFF (1024mb) - virtual 4k pages
 * 0x40000000 - 0x7FFFFFFF (1024mb) - virtual 64k pages
 * 0x80000000 - 0x8BFFFFFF ( 192mb) - xex 64k pages
 * 0x8C000000 - 0x8FFFFFFF (  64mb) - xex 64k pages (encrypted)
 * 0x90000000 - 0x9FFFFFFF ( 256mb) - xex 4k pages
 * 0xA0000000 - 0xBFFFFFFF ( 512mb) - physical 64k pages
 * 0xC0000000 - 0xDFFFFFFF          - physical 16mb pages
 * 0xE0000000 - 0xFFFFFFFF          - physical 4k pages
 *
 * We use the host OS to create an entire addressable range for this. That way
 * we don't have to emulate a TLB. It'd be really cool to pass through page
 * sizes or use madvice to let the OS know what to expect.
 *
 * We create our own heap of committed memory that lives at
 * memory_HEAP_LOW to memory_HEAP_HIGH - all normal user allocations
 * come from there. Since the Xbox has no paging, we know that the size of
 * this heap will never need to be larger than ~512MB (realistically, smaller
 * than that). We place it far away from the XEX data and keep the memory
 * around it uncommitted so that we have some warning if things go astray.
 *
 * For XEX/GPU/etc data we allow placement allocations (base_address != 0) and
 * commit the requested memory as needed. This bypasses the standard heap, but
 * XEXs should never be overwriting anything so that's fine. We can also query
 * for previous commits and assert that we really isn't committing twice.
 *
 * GPU memory is mapped onto the lower 512mb of the virtual 4k range (0).
 * So 0xA0000000 = 0x00000000. A more sophisticated allocator could handle
 * this.
 */

static Memory* active_memory_ = nullptr;

void CrashDump() {
  static std::atomic<int> in_crash_dump(0);
  if (in_crash_dump.fetch_add(1)) {
    xe::FatalError(
        "Hard crash: the memory system crashed while dumping a crash dump.");
    return;
  }
  active_memory_->DumpMap();
  --in_crash_dump;
}

static inline bool ShouldSkipHostCommit(const BaseHeap& heap) {
  // Any mprotect over an imported range invalidates the GPU's page pin, and the
  // mapping is already RW from MapViews, so the commit is a no-op regardless.
  if (heap.skip_host_protect()) {
    return true;
  }
#if XE_PLATFORM_MAC
  // On macOS ARM64 the host page size is 16 KB, and mprotect-based "commit"
  // creates fragmentation in the 0..512 MB parent physical heap.
  if (heap.heap_type() == HeapType::kGuestPhysical && heap.heap_base() == 0x0 &&
      xe::memory::page_size() > 0x1000) {
    return true;
  }
#elif XE_PLATFORM_LINUX
  // When the host page size is larger than 4 KB (e.g. 64 KB on some ARM64
  // Linux kernels), mprotect on 4 KB guest page boundaries fails with EINVAL.
  // All heaps are backed by a shared file mapping (MapFileView) that is
  // already mapped RW, so the commit is a no-op — skip it.
  if (xe::memory::page_size() > 0x1000) {
    return true;
  }
#endif
  return false;
}

void RandomizeMemory(void* range_start, uint32_t size) {
  if (!cvars::scribble_heap) {
    return;
  }

  if (!cvars::scribble_heap_value) {
    std::random_device rd;
    std::mt19937 gen(rd());
    std::uniform_int_distribution<> dis(0, std::numeric_limits<uint8_t>::max());

    std::generate(static_cast<char*>(range_start),
                  static_cast<char*>(range_start) + size,
                  [&]() { return dis(gen); });
  } else {
    std::memset(range_start, cvars::scribble_heap_value, size);
  }
}

Memory::Memory() {
  system_page_size_ = uint32_t(xe::memory::page_size());
  system_allocation_granularity_ =
      uint32_t(xe::memory::allocation_granularity());
  assert_zero(active_memory_);
  active_memory_ = this;
}

Memory::~Memory() {
  assert_true(active_memory_ == this);
  active_memory_ = nullptr;

  // Uninstall the MMIO handler, as we won't be able to service more
  // requests.
  mmio_handler_.reset();

  for (auto invalidation_callback : physical_memory_invalidation_callbacks_) {
    delete invalidation_callback;
  }

  heaps_.v00000000.Dispose();
  heaps_.v40000000.Dispose();
  heaps_.v80000000.Dispose();
  heaps_.v90000000.Dispose();
  heaps_.vA0000000.Dispose();
  heaps_.vC0000000.Dispose();
  heaps_.vE0000000.Dispose();
  heaps_.physical.Dispose();

  // Unmap all views and close mapping.
  if (mapping_ != xe::memory::kFileMappingHandleInvalid) {
    UnmapViews();
    xe::memory::CloseFileMappingHandle(mapping_, file_name_);
    mapping_base_ = nullptr;
    mapping_ = xe::memory::kFileMappingHandleInvalid;
  }

  virtual_membase_ = nullptr;
  physical_membase_ = nullptr;
}

bool Memory::Initialize() {
  // hakuX-Boosted: unique to this process and this Memory (see
  // UniqueFileMappingName).
  file_name_ = xe::memory::UniqueFileMappingName("xenia_memory");

  // Create main page file-backed mapping. This is all reserved but
  // uncommitted (so it shouldn't expand page file).
  // Entire 4gb space + 512mb physical, plus alignment slack for 4K offset
  // mappings on platforms with larger pages.
  const size_t mapping_size =
      xe::round_up(0x120000000ull + system_allocation_granularity_,
                   system_allocation_granularity_);
  mapping_ = xe::memory::CreateFileMappingHandle(
      file_name_, mapping_size, xe::memory::PageAccess::kReadWrite, false);
  if (mapping_ == xe::memory::kFileMappingHandleInvalid) {
    XELOGE("Unable to reserve the 4gb guest address space.");
    assert_always();
    return false;
  }

#if XE_PLATFORM_MAC
  // On macOS, reserve a contiguous region chosen by the OS, then map views
  // into it at fixed offsets.
  if (MapViewsMac()) {
    XELOGE("Unable to find a continuous block in the 64bit address space.");
    assert_always();
    return false;
  }
  mapping_base_ = views_.all_views[0];
#else
  // Attempt to create our views. This may fail at the first address
  // we pick, so try a few times.
  mapping_base_ = 0;
#if !XE_PLATFORM_xendroid
    for (size_t n = 32; n < 64; n++) {
      auto mapping_base = reinterpret_cast<uint8_t*>(1ull << n);
      if (!MapViews(mapping_base)) {
        mapping_base_ = mapping_base;
        break;
      }
    }
#else
    assert(cvars::mmap_address_high>=1&&cvars::mmap_address_high<=124);
    auto mapping_base = reinterpret_cast<uint8_t*>(uint64_t(cvars::mmap_address_high+0) << 32);
    if (!MapViews(mapping_base)) {
        mapping_base_ = mapping_base;
    } else {
        assert_always();
        return false;
    }
#endif
  if (!mapping_base_) {
    XELOGE("Unable to find a continuous block in the 64bit address space.");
    assert_always();
    return false;
  }
#endif
  virtual_membase_ = mapping_base_;
  physical_membase_ = mapping_base_ + 0x100000000ull;

  // Prepare virtual heaps.
  heaps_.v00000000.Initialize(this, virtual_membase_, HeapType::kGuestVirtual,
                              0x00000000, 0x40000000, 4096);
  heaps_.v40000000.Initialize(this, virtual_membase_, HeapType::kGuestVirtual,
                              0x40000000, 0x40000000 - 0x01000000, 64 * 1024);
  heaps_.v80000000.Initialize(this, virtual_membase_, HeapType::kGuestXex,
                              0x80000000, 0x10000000, 64 * 1024);
  heaps_.v90000000.Initialize(this, virtual_membase_, HeapType::kGuestXex,
                              0x90000000, 0x10000000, 4096);

  // Prepare physical heaps.
  heaps_.physical.Initialize(this, physical_membase_, HeapType::kGuestPhysical,
                             0x00000000, 0x20000000, 4096);
  heaps_.vA0000000.Initialize(this, virtual_membase_, HeapType::kGuestPhysical,
                              0xA0000000, 0x20000000, 64 * 1024,
                              &heaps_.physical);
  heaps_.vC0000000.Initialize(this, virtual_membase_, HeapType::kGuestPhysical,
                              0xC0000000, 0x20000000, 16 * 1024 * 1024,
                              &heaps_.physical);
  heaps_.vE0000000.Initialize(this, virtual_membase_, HeapType::kGuestPhysical,
                              0xE0000000, 0x1FD00000, 4096, &heaps_.physical);

  // hakuX-Boosted: the watch counters, and userfaultfd write-protection for
  // the three guest views of physical memory (the only places watches are
  // armed). The views are adjacent and registered as one range, before
  // anything in them is watched. Where it cannot be had the heaps keep to
  // mprotect, and the reason is in the log.
  xe::memory::set_watch_stats_enabled(cvars::memory_watch_log);
  if (cvars::memory_watch_lean_fault_handler) {
    // The whole mapping: the 4 GB of guest virtual views and the 512 MB
    // physical view after them. No fibre stack can lie inside it.
    ExceptionHandler::SetNoStackOverflowRange(
        virtual_membase_, physical_membase_ + 0x20000000ull);
  }
  if (cvars::memory_watch_uffd) {
    if (xe::memory::WriteWatchInitialize() &&
        xe::memory::WriteWatchRegister(virtual_membase_ + 0xA0000000ull,
                                       0x60000000ull)) {
      heaps_.vA0000000.set_kernel_write_watch(true);
      heaps_.vC0000000.set_kernel_write_watch(true);
      heaps_.vE0000000.set_kernel_write_watch(true);
      XELOGI("Memory: write watches use userfaultfd write-protection");
    } else {
      XELOGW("Memory: memory_watch_uffd is set but not available, write "
             "watches use mprotect");
    }
  }

  // Protect the first and last 64kb of memory.
  heaps_.v00000000.AllocFixed(
      0x00000000, 0x10000, 0x10000,
      kMemoryAllocationReserve | kMemoryAllocationCommit,
      !cvars::protect_zero ? kMemoryProtectRead | kMemoryProtectWrite
                           : kMemoryProtectNoAccess);
  heaps_.physical.AllocFixed(0x1FFF0000, 0x10000, 0x10000,
                             kMemoryAllocationReserve, kMemoryProtectNoAccess);

  // GPU writeback.
  // 0xC... is physical, 0x7F... is virtual. We may need to overlay these.
  heaps_.vC0000000.AllocFixed(
      0xC0000000, 0x01000000, 32,
      kMemoryAllocationReserve | kMemoryAllocationCommit,
      kMemoryProtectRead | kMemoryProtectWrite);

  // TODO(Gliniak): Seems like GPU has access to whole physical memory range
  // without any restriction. This however needs some form of validation.
  // That's why we're commiting whole physical memory range and deal with
  // allocations issues on custom page protection level.
  // Commit the entire 512MB physical memory range
  xe::memory::AllocFixed(heaps_.physical.TranslateRelative(0x01000000),
                         0x1F000000, xe::memory::AllocationType::kCommit,
                         xe::memory::PageAccess::kReadWrite);

  // Add handlers for MMIO.
  mmio_handler_ = cpu::MMIOHandler::Install(
      virtual_membase_, physical_membase_, physical_membase_ + 0x1FFFFFFF,
      HostToGuestVirtualThunk, this, AccessViolationCallbackThunk, this,
      nullptr, nullptr);
  if (!mmio_handler_) {
    XELOGE("Unable to install MMIO handlers");
    assert_always();
    return false;
  }

  // ?
  uint32_t unk_phys_alloc;
  heaps_.vA0000000.Alloc(0x340000, 64 * 1024, kMemoryAllocationReserve,
                         kMemoryProtectNoAccess, true, &unk_phys_alloc);

  uint32_t unknown_xex_range;  // Probably hypervisor?
  heaps_.v80000000.Alloc(0x40000, 4 * 1024, kMemoryAllocationCommit,
                         kMemoryProtectRead | kMemoryProtectWrite, false,
                         &unknown_xex_range);

  // Value taken from 544307D5. Title explicitly access this address and this is
  // a value underneath it (It's constant between multiple runs)
  uint32_t value_to_write = xe::byte_swap(0x2a6e3f38);
  memcpy(TranslateVirtual(0x80000000 + 0x1C), &value_to_write,
         sizeof(uint32_t));

  return true;
}

void Memory::SetMMIOExceptionRecordingCallback(
    cpu::MmioAccessRecordCallback callback, void* context) {
  mmio_handler_->SetMMIOExceptionRecordingCallback(callback, context);
}

static const struct {
  uint64_t virtual_address_start;
  uint64_t virtual_address_end;
  uint64_t target_address;
} map_info[] = {
    // (1024mb) - virtual 4k pages
    {
        0x00000000,
        0x3FFFFFFF,
        0x0000000000000000ull,
    },
    // (1024mb) - virtual 64k pages (cont)
    {
        0x40000000,
        0x7EFFFFFF,
        0x0000000040000000ull,
    },
    //   (16mb) - GPU writeback + 15mb of XPS?
    {
        0x7F000000,
        0x7FFFFFFF,
        0x0000000100000000ull,
    },
    //  (256mb) - xex 64k pages
    {
        0x80000000,
        0x8FFFFFFF,
        0x0000000080000000ull,
    },
    //  (256mb) - xex 4k pages
    {
        0x90000000,
        0x9FFFFFFF,
        0x0000000080000000ull,
    },
    //  (512mb) - physical 64k pages
    {
        0xA0000000,
        0xBFFFFFFF,
        0x0000000100000000ull,
    },
    //          - physical 16mb pages
    {
        0xC0000000,
        0xDFFFFFFF,
        0x0000000100000000ull,
    },
    //          - physical 4k pages
    {
        0xE0000000,
        0xFFFFFFFF,
        0x0000000100001000ull,
    },
    //          - physical raw
    {
        0x100000000,
        0x11FFFFFFF,
        0x0000000100000000ull,
    },
};
#if XE_PLATFORM_MAC
int Memory::MapViewsMac() {
  assert_true(xe::countof(map_info) == xe::countof(views_.all_views));

  // macOS does not guarantee that a non-MAP_FIXED mmap will honor the requested
  // address. Reserve a contiguous address range first, then MAP_FIXED each view
  // within that reserved range to keep the guest layout identical to Windows.
  const size_t total_size =
      map_info[xe::countof(map_info) - 1].virtual_address_end -
      map_info[0].virtual_address_start + 1;

  void* reserved_base =
      mmap(nullptr, total_size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (reserved_base == MAP_FAILED) {
    XELOGE("MapViewsMac: reserve failed: {}", std::strerror(errno));
    return 1;
  }

  uint8_t* mapping_base = reinterpret_cast<uint8_t*>(reserved_base);
  uint64_t granularity_mask = ~uint64_t(system_allocation_granularity_ - 1);

  for (size_t n = 0; n < xe::countof(map_info); n++) {
    size_t view_size =
        map_info[n].virtual_address_end - map_info[n].virtual_address_start + 1;
    size_t file_offset = map_info[n].target_address & granularity_mask;
    void* target_address = mapping_base + map_info[n].virtual_address_start;
    void* result = mmap(target_address, view_size, PROT_READ | PROT_WRITE,
                        MAP_SHARED | MAP_FIXED, mapping_, file_offset);
    if (result == MAP_FAILED || result != target_address) {
      int err = errno;
      XELOGE(
          "MapViewsMac: map failed view {} addr 0x{:016X} size 0x{:X} "
          "offset 0x{:X} err {} ({})",
          n, reinterpret_cast<uintptr_t>(target_address), view_size,
          file_offset, err, std::strerror(err));
      munmap(reserved_base, total_size);
      for (auto& view : views_.all_views) {
        view = nullptr;
      }
      return 1;
    }
    views_.all_views[n] = reinterpret_cast<uint8_t*>(result);
  }

  return 0;
}
#endif  // XE_PLATFORM_MAC

int Memory::MapViews(uint8_t* mapping_base) {
  assert_true(xe::countof(map_info) == xe::countof(views_.all_views));
  // 0xE0000000 4 KB offset is emulated via host_address_offset and on the CPU
  // side if system allocation granularity is bigger than 4 KB.
  uint64_t granularity_mask = ~uint64_t(system_allocation_granularity_ - 1);
  for (size_t n = 0; n < xe::countof(map_info); n++) {
    views_.all_views[n] = reinterpret_cast<uint8_t*>(xe::memory::MapFileView(
        mapping_, mapping_base + map_info[n].virtual_address_start,
        map_info[n].virtual_address_end - map_info[n].virtual_address_start + 1,
        xe::memory::PageAccess::kReadWrite,
        map_info[n].target_address & granularity_mask));
    if (!views_.all_views[n]) {
      // Failed, so bail and try again.
      UnmapViews();
      return 1;
    }
  }
  return 0;
}

void Memory::UnmapViews() {
  for (size_t n = 0; n < xe::countof(views_.all_views); n++) {
    if (views_.all_views[n]) {
      size_t length = map_info[n].virtual_address_end -
                      map_info[n].virtual_address_start + 1;
      xe::memory::UnmapFileView(mapping_, views_.all_views[n], length);
    }
  }
}

void Memory::Reset() {
  heaps_.v00000000.Reset();
  heaps_.v40000000.Reset();
  heaps_.v80000000.Reset();
  heaps_.v90000000.Reset();
  heaps_.physical.Reset();
}
// clang does not like non-standard layout offsetof
#if XE_COMPILER_MSVC == 1 && XE_COMPILER_CLANG_CL == 0
XE_NOALIAS
const BaseHeap* Memory::LookupHeap(uint32_t address) const {
#define HEAP_INDEX(name) \
  offsetof(Memory, heaps_.name) - offsetof(Memory, heaps_)

  const char* heap_select = (const char*)&this->heaps_;

  unsigned selected_heap_offset = 0;
  unsigned high_nibble = address >> 28;

  if (high_nibble < 0x4) {
    selected_heap_offset = HEAP_INDEX(v00000000);
  } else if (address < 0x7F000000) {
    selected_heap_offset = HEAP_INDEX(v40000000);
  } else if (high_nibble < 0x8) {
    heap_select = nullptr;
    // return nullptr;
  } else if (high_nibble < 0x9) {
    selected_heap_offset = HEAP_INDEX(v80000000);
    // return &heaps_.v80000000;
  } else if (high_nibble < 0xA) {
    // return &heaps_.v90000000;
    selected_heap_offset = HEAP_INDEX(v90000000);
  } else if (high_nibble < 0xC) {
    // return &heaps_.vA0000000;
    selected_heap_offset = HEAP_INDEX(vA0000000);
  } else if (high_nibble < 0xE) {
    // return &heaps_.vC0000000;
    selected_heap_offset = HEAP_INDEX(vC0000000);
  } else if (address < 0xFFD00000) {
    // return &heaps_.vE0000000;
    selected_heap_offset = HEAP_INDEX(vE0000000);
  } else {
    //  return nullptr;
    heap_select = nullptr;
  }
  return reinterpret_cast<const BaseHeap*>(selected_heap_offset + heap_select);
}
#else
XE_NOALIAS
const BaseHeap* Memory::LookupHeap(uint32_t address) const {
  if (address < 0x40000000) {
    return &heaps_.v00000000;
  } else if (address < 0x7F000000) {
    return &heaps_.v40000000;
  } else if (address < 0x80000000) {
    return nullptr;
  } else if (address < 0x90000000) {
    return &heaps_.v80000000;
  } else if (address < 0xA0000000) {
    return &heaps_.v90000000;
  } else if (address < 0xC0000000) {
    return &heaps_.vA0000000;
  } else if (address < 0xE0000000) {
    return &heaps_.vC0000000;
  } else if (address < 0xFFD00000) {
    return &heaps_.vE0000000;
  } else {
    return nullptr;
  }
}
#endif
BaseHeap* Memory::LookupHeapByType(bool physical, uint32_t page_size) {
  if (physical) {
    if (page_size <= 4096) {
      return &heaps_.vE0000000;
    } else if (page_size <= 64 * 1024) {
      return &heaps_.vA0000000;
    } else {
      return &heaps_.vC0000000;
    }
  } else {
    if (page_size <= 4096) {
      return &heaps_.v00000000;
    } else {
      return &heaps_.v40000000;
    }
  }
}

VirtualHeap* Memory::GetPhysicalHeap() { return &heaps_.physical; }

void Memory::GetHeapsPageStatsSummary(const BaseHeap* const* provided_heaps,
                                      size_t heaps_count,
                                      uint32_t& unreserved_pages,
                                      uint32_t& reserved_pages,
                                      uint32_t& used_pages,
                                      uint32_t& reserved_bytes) {
  auto lock = global_critical_region_.Acquire();
  for (size_t i = 0; i < heaps_count; i++) {
    const BaseHeap* heap = provided_heaps[i];
    uint32_t heap_unreserved_pages = heap->unreserved_page_count();
    uint32_t heap_reserved_pages = heap->reserved_page_count();

    unreserved_pages += heap_unreserved_pages;
    reserved_pages += heap_reserved_pages;
    used_pages += ((heap->total_page_count() - heap_unreserved_pages) *
                   heap->page_size()) /
                  4096;
    reserved_bytes += heap_reserved_pages * heap->page_size();
  }
}

uint32_t Memory::HostToGuestVirtual(const void* host_address) const {
  size_t virtual_address = reinterpret_cast<size_t>(host_address) -
                           reinterpret_cast<size_t>(virtual_membase_);
  uint32_t vE0000000_host_offset = heaps_.vE0000000.host_address_offset();
  size_t vE0000000_host_base =
      size_t(heaps_.vE0000000.heap_base()) + vE0000000_host_offset;
  if (virtual_address >= vE0000000_host_base &&
      virtual_address <=
          (vE0000000_host_base + (heaps_.vE0000000.heap_size() - 1))) {
    virtual_address -= vE0000000_host_offset;
  }
  return uint32_t(virtual_address);
}

uint32_t Memory::HostToGuestVirtualThunk(const void* context,
                                         const void* host_address) {
  return reinterpret_cast<const Memory*>(context)->HostToGuestVirtual(
      host_address);
}

uint32_t Memory::GetPhysicalAddress(uint32_t address) const {
  const BaseHeap* heap = LookupHeap(address);
  if (!heap) {
    return UINT32_MAX;
  }

  // Assumption that we already received physical address, so just return it.
  if (heap->heap_type() != HeapType::kGuestPhysical && address < 0x1FFFFFFF) {
    return address;
  }

  return static_cast<const PhysicalHeap*>(heap)->GetPhysicalAddress(address);
}

void Memory::Zero(uint32_t address, uint32_t size) {
  std::memset(TranslateVirtual(address), 0, size);
}

void Memory::Fill(uint32_t address, uint32_t size, uint8_t value) {
  std::memset(TranslateVirtual(address), value, size);
}

void Memory::Copy(uint32_t dest, uint32_t src, uint32_t size) {
  uint8_t* pdest = TranslateVirtual(dest);
  const uint8_t* psrc = TranslateVirtual(src);
  std::memcpy(pdest, psrc, size);
}

uint32_t Memory::SearchAligned(uint32_t start, uint32_t end,
                               const uint32_t* values, size_t value_count) {
  assert_true(start <= end);
  auto p = TranslateVirtual<const uint32_t*>(start);
  auto pe = TranslateVirtual<const uint32_t*>(end);
  while (p != pe) {
    if (*p == values[0]) {
      const uint32_t* pc = p + 1;
      size_t matched = 1;
      for (size_t n = 1; n < value_count; n++, pc++) {
        if (*pc != values[n]) {
          break;
        }
        matched++;
      }
      if (matched == value_count) {
        return HostToGuestVirtual(p);
      }
    }
    p++;
  }
  return 0;
}

bool Memory::AddVirtualMappedRange(uint32_t virtual_address, uint32_t mask,
                                   uint32_t size, void* context,
                                   cpu::MMIOReadCallback read_callback,
                                   cpu::MMIOWriteCallback write_callback) {
  if (!xe::memory::AllocFixed(TranslateVirtual(virtual_address), size,
                              xe::memory::AllocationType::kCommit,
                              xe::memory::PageAccess::kNoAccess)) {
    XELOGE("Unable to map range; commit/protect failed");
    return false;
  }
  return mmio_handler_->RegisterRange(virtual_address, mask, size, context,
                                      read_callback, write_callback);
}

cpu::MMIORange* Memory::LookupVirtualMappedRange(uint32_t virtual_address) {
  return mmio_handler_->LookupRange(virtual_address);
}

bool Memory::AccessViolationCallback(
    global_unique_lock_type global_lock_locked_once, void* host_address,
    bool is_write) {
  // Access via physical_membase_ is special, when need to bypass everything
  // (for instance, for a data provider to actually write the data) so only
  // triggering callbacks on virtual memory regions.
  if (reinterpret_cast<size_t>(host_address) <
          reinterpret_cast<size_t>(virtual_membase_) ||
      reinterpret_cast<size_t>(host_address) >=
          reinterpret_cast<size_t>(physical_membase_)) {
    return false;
  }
  uint32_t virtual_address = HostToGuestVirtual(host_address);
  BaseHeap* heap = LookupHeap(virtual_address);
  if (heap->heap_type() != HeapType::kGuestPhysical) {
    return false;
  }

  // Access violation callbacks from the guest are triggered when the global
  // critical region mutex is locked once.
  //
  // Will be rounded to physical page boundaries internally, so just pass 1 as
  // the length - guranteed not to cross page boundaries also.
  auto physical_heap = static_cast<PhysicalHeap*>(heap);
  // hakuX-Boosted: the last argument marks the call as a fault.
  return physical_heap->TriggerCallbacks(std::move(global_lock_locked_once),
                                         virtual_address, 1, is_write, false,
                                         true, false, true);
}

bool Memory::AccessViolationCallbackThunk(
    global_unique_lock_type global_lock_locked_once, void* context,
    void* host_address, bool is_write) {
  return reinterpret_cast<Memory*>(context)->AccessViolationCallback(
      std::move(global_lock_locked_once), host_address, is_write);
}

bool Memory::TriggerPhysicalMemoryCallbacks(
    global_unique_lock_type global_lock_locked_once, uint32_t virtual_address,
    uint32_t length, bool is_write, bool unwatch_exact_range, bool unprotect) {
  BaseHeap* heap = LookupHeap(virtual_address);
  if (heap->heap_type() == HeapType::kGuestPhysical) {
    auto physical_heap = static_cast<PhysicalHeap*>(heap);
    return physical_heap->TriggerCallbacks(std::move(global_lock_locked_once),
                                           virtual_address, length, is_write,
                                           unwatch_exact_range, unprotect);
  }
  return false;
}

void* Memory::RegisterPhysicalMemoryInvalidationCallback(
    PhysicalMemoryInvalidationCallback callback, void* callback_context) {
  auto entry = new std::pair<PhysicalMemoryInvalidationCallback, void*>(
      callback, callback_context);
  auto lock = global_critical_region_.Acquire();
  physical_memory_invalidation_callbacks_.push_back(entry);
  return entry;
}

void Memory::UnregisterPhysicalMemoryInvalidationCallback(
    void* callback_handle) {
  auto entry =
      reinterpret_cast<std::pair<PhysicalMemoryInvalidationCallback, void*>*>(
          callback_handle);
  {
    auto lock = global_critical_region_.Acquire();
    auto it = std::find(physical_memory_invalidation_callbacks_.begin(),
                        physical_memory_invalidation_callbacks_.end(), entry);
    assert_true(it != physical_memory_invalidation_callbacks_.end());
    if (it != physical_memory_invalidation_callbacks_.end()) {
      physical_memory_invalidation_callbacks_.erase(it);
    }
  }
  delete entry;
}

void* Memory::RegisterPhysicalMemoryReadCallback(
    PhysicalMemoryReadCallback callback, void* callback_context) {
  auto entry = new std::pair<PhysicalMemoryReadCallback, void*>(
      callback, callback_context);
  auto lock = global_critical_region_.Acquire();
  physical_memory_read_callbacks_.push_back(entry);
  return entry;
}

void Memory::UnregisterPhysicalMemoryReadCallback(void* callback_handle) {
  auto entry = reinterpret_cast<std::pair<PhysicalMemoryReadCallback, void*>*>(
      callback_handle);
  {
    auto lock = global_critical_region_.Acquire();
    auto it = std::find(physical_memory_read_callbacks_.begin(),
                        physical_memory_read_callbacks_.end(), entry);
    assert_true(it != physical_memory_read_callbacks_.end());
    if (it != physical_memory_read_callbacks_.end()) {
      physical_memory_read_callbacks_.erase(it);
    }
  }
  delete entry;
}

// hakuX-Boosted: the memory_watch_log line. Called where watches are armed
// (the GPU command thread, many times a frame), never from the fault handler,
// so it may format and log. One caller a second wins the exchange and prints
// the difference from the previous line.
static void LogWatchStatsIfDue() {
  static std::atomic<uint64_t> next_due_ns{0};
  static uint64_t last_ns = 0;
  static uint64_t last[20] = {};
  uint64_t now_ns = uint64_t(
      std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now().time_since_epoch())
          .count());
  uint64_t due_ns = next_due_ns.load(std::memory_order_relaxed);
  if (now_ns < due_ns) {
    return;
  }
  if (!next_due_ns.compare_exchange_strong(due_ns, now_ns + 1000000000ull,
                                           std::memory_order_relaxed)) {
    return;
  }
  xe::memory::WatchCounters& c = xe::memory::watch_counters();
  const uint64_t now[20] = {
      c.mprotect_calls.load(std::memory_order_relaxed),
      c.mprotect_pages.load(std::memory_order_relaxed),
      c.arm_requests.load(std::memory_order_relaxed),
      c.arm_request_pages.load(std::memory_order_relaxed),
      c.arm_calls.load(std::memory_order_relaxed),
      c.arm_pages.load(std::memory_order_relaxed),
      c.arm_ahead_pages.load(std::memory_order_relaxed),
      c.arm_bridged_pages.load(std::memory_order_relaxed),
      c.unwatch_calls.load(std::memory_order_relaxed),
      c.unwatch_pages.load(std::memory_order_relaxed),
      c.uffd_calls.load(std::memory_order_relaxed),
      c.uffd_failures.load(std::memory_order_relaxed),
      c.fault_signals.load(std::memory_order_relaxed),
      c.fault_ns.load(std::memory_order_relaxed),
      c.fault_watch_hits.load(std::memory_order_relaxed),
      c.fault_ahead_hits.load(std::memory_order_relaxed),
      c.fault_read_hits.load(std::memory_order_relaxed),
      c.fault_races.load(std::memory_order_relaxed),
      c.fault_unhandled.load(std::memory_order_relaxed),
      c.announced_triggers.load(std::memory_order_relaxed),
  };
  uint64_t fault_ns_max = c.fault_ns_max.exchange(0, std::memory_order_relaxed);
  uint64_t guest_protect_calls =
      c.guest_protect_calls.exchange(0, std::memory_order_relaxed);
  uint64_t guest_protect_unchanged =
      c.guest_protect_unchanged.exchange(0, std::memory_order_relaxed);
  if (due_ns != 0) {
    uint64_t d[20];
    for (size_t i = 0; i < 20; ++i) {
      d[i] = now[i] - last[i];
    }
    XELOGI(
        "memory watch: {} ms: mprotect {} calls {} pages; armed {} calls {} "
        "pages for {} requests of {} pages (ahead {} bridged {}); lifted {} "
        "calls {} pages; uffd {} ioctls {} failed; faults {} signals {} us "
        "in handler (longest {} us): watch {} ahead {} read {} raced {} "
        "unhandled {}; announced {}; guest protect {} ({} unchanged)",
        (now_ns - last_ns) / 1000000, d[0], d[1], d[4], d[5], d[2], d[3], d[6],
        d[7], d[8], d[9], d[10], d[11], d[12], d[13] / 1000,
        fault_ns_max / 1000, d[14], d[15], d[16], d[17], d[18], d[19],
        guest_protect_calls, guest_protect_unchanged);
  }
  for (size_t i = 0; i < 20; ++i) {
    last[i] = now[i];
  }
  last_ns = now_ns;
}

void Memory::EnablePhysicalMemoryAccessCallbacks(
    uint32_t physical_address, uint32_t length,
    bool enable_invalidation_notifications, bool enable_data_providers) {
  // hakuX-Boosted: the once-a-second counters line, when asked for.
  if (xe::memory::watch_stats_enabled()) {
    LogWatchStatsIfDue();
    xe::memory::WatchCounters& counters = xe::memory::watch_counters();
    counters.arm_requests.fetch_add(1, std::memory_order_relaxed);
    counters.arm_request_pages.fetch_add(
        (uint64_t(length) + (system_page_size_ - 1)) / system_page_size_,
        std::memory_order_relaxed);
  }
  heaps_.vA0000000.EnableAccessCallbacks(physical_address, length,
                                         enable_invalidation_notifications,
                                         enable_data_providers);
  heaps_.vC0000000.EnableAccessCallbacks(physical_address, length,
                                         enable_invalidation_notifications,
                                         enable_data_providers);
  heaps_.vE0000000.EnableAccessCallbacks(physical_address, length,
                                         enable_invalidation_notifications,
                                         enable_data_providers);
}

void Memory::SetPhysicalAliasSkipHostProtect(bool skip) {
  heaps_.physical.set_skip_host_protect(skip);
}

uint32_t Memory::SystemHeapAlloc(uint32_t size, uint32_t alignment,
                                 uint32_t system_heap_flags) {
  // TODO(benvanik): lightweight pool.
  bool is_physical = !!(system_heap_flags & kSystemHeapPhysical);
  auto heap = LookupHeapByType(is_physical, 4096);
  uint32_t address;
  if (!heap->AllocSystemHeap(
          size, alignment, kMemoryAllocationReserve | kMemoryAllocationCommit,
          kMemoryProtectRead | kMemoryProtectWrite, false, &address)) {
    return 0;
  }
  Zero(address, size);
  return address;
}

void Memory::SystemHeapFree(uint32_t address, uint32_t* out_region_size) {
  if (!address) {
    return;
  }
  // TODO(benvanik): lightweight pool.
  auto heap = LookupHeap(address);
  heap->Release(address, out_region_size);
}

void Memory::DumpMap() {
  XELOGE("==================================================================");
  XELOGE("Memory Dump");
  XELOGE("==================================================================");
  XELOGE("               System Page Size: {0} ({0:08X})", system_page_size_);
  XELOGE("  System Allocation Granularity: {0} ({0:08X})",
         system_allocation_granularity_);
  XELOGE("                Virtual Membase: {}",
         static_cast<void*>(virtual_membase_));
  XELOGE("               Physical Membase: {}",
         static_cast<void*>(physical_membase_));
  XELOGE("");
  XELOGE("------------------------------------------------------------------");
  XELOGE("Virtual Heaps");
  XELOGE("------------------------------------------------------------------");
  XELOGE("");
  heaps_.v00000000.DumpMap();
  heaps_.v40000000.DumpMap();
  heaps_.v80000000.DumpMap();
  heaps_.v90000000.DumpMap();
  XELOGE("");
  XELOGE("------------------------------------------------------------------");
  XELOGE("Physical Heaps");
  XELOGE("------------------------------------------------------------------");
  XELOGE("");
  heaps_.physical.DumpMap();
  heaps_.vA0000000.DumpMap();
  heaps_.vC0000000.DumpMap();
  heaps_.vE0000000.DumpMap();
  XELOGE("");
}

bool Memory::Save(ByteStream* stream) {
  XELOGD("Serializing memory...");
  heaps_.v00000000.Save(stream);
  heaps_.v40000000.Save(stream);
  heaps_.v80000000.Save(stream);
  heaps_.v90000000.Save(stream);
  heaps_.physical.Save(stream);

  return true;
}

bool Memory::Restore(ByteStream* stream) {
  XELOGD("Restoring memory...");
  heaps_.v00000000.Restore(stream);
  heaps_.v40000000.Restore(stream);
  heaps_.v80000000.Restore(stream);
  heaps_.v90000000.Restore(stream);
  heaps_.physical.Restore(stream);

  return true;
}

uint32_t FromPageAccess(xe::memory::PageAccess protect) {
  switch (protect) {
    case memory::PageAccess::kNoAccess:
      return kMemoryProtectNoAccess;
    case memory::PageAccess::kReadOnly:
      return kMemoryProtectRead;
    case memory::PageAccess::kReadWrite:
      return kMemoryProtectRead | kMemoryProtectWrite;
    case memory::PageAccess::kExecuteReadOnly:
      // Guest memory cannot be executable - this should never happen :)
      assert_always();
      return kMemoryProtectRead;
    case memory::PageAccess::kExecuteReadWrite:
      // Guest memory cannot be executable - this should never happen :)
      assert_always();
      return kMemoryProtectRead | kMemoryProtectWrite;
  }

  return kMemoryProtectNoAccess;
}

BaseHeap::BaseHeap()
    : membase_(nullptr), heap_base_(0), heap_size_(0), page_size_(0) {}

BaseHeap::~BaseHeap() = default;

void BaseHeap::Initialize(Memory* memory, uint8_t* membase, HeapType heap_type,
                          uint32_t heap_base, uint32_t heap_size,
                          uint32_t page_size, uint32_t host_address_offset) {
  memory_ = memory;
  membase_ = membase;
  heap_type_ = heap_type;
  heap_base_ = heap_base;
  heap_size_ = heap_size;
  page_size_ = page_size;
  xenia_assert(xe::is_pow2(page_size_));
  page_size_shift_ = xe::log2_floor(page_size_);
  host_address_offset_ = host_address_offset;
  page_table_.resize(heap_size / page_size);
  unreserved_page_count_ = uint32_t(page_table_.size());
  committed_page_count_ = 0;  // hakuX-Boosted

  // Initialize free block tracker with a single block covering the entire heap.
  free_blocks_.clear();
  free_blocks_[0] = uint32_t(page_table_.size());
}

void BaseHeap::Dispose() {
  // Walk table and release all regions.
  for (uint32_t page_number = 0; page_number < page_table_.size();
       ++page_number) {
    auto& page_entry = page_table_[page_number];
    if (page_entry.state) {
      xe::memory::DeallocFixed(TranslateRelative(page_number * page_size_),
                               page_entry.region_page_count * page_size_,
                               xe::memory::DeallocationType::kRelease);
      page_number += page_entry.region_page_count;
    }
  }
  free_blocks_.clear();
}

void BaseHeap::DumpMap() {
  auto global_lock = global_critical_region_.Acquire();
  XELOGE("------------------------------------------------------------------");
  XELOGE("Heap: {:08X}-{:08X}", heap_base_, heap_base_ + (heap_size_ - 1));
  XELOGE("------------------------------------------------------------------");
  XELOGE("            Heap Base: {:08X}", heap_base_);
  XELOGE("            Heap Size: {0} ({0:08X})", heap_size_);
  XELOGE("            Page Size: {0} ({0:08X})", page_size_);
  XELOGE("           Page Count: {}", page_table_.size());
  XELOGE("  Host Address Offset: {0} ({0:08X})", host_address_offset_);
  bool is_empty_span = false;
  uint32_t empty_span_start = 0;
  for (uint32_t i = 0; i < uint32_t(page_table_.size()); ++i) {
    auto& page = page_table_[i];
    if (!page.state) {
      if (!is_empty_span) {
        is_empty_span = true;
        empty_span_start = i;
      }
      continue;
    }
    if (is_empty_span) {
      XELOGE("  {:08X}-{:08X} {:6d}p {:10d}b unreserved",
             heap_base_ + empty_span_start * page_size_,
             heap_base_ + i * page_size_, i - empty_span_start,
             (i - empty_span_start) * page_size_);
      is_empty_span = false;
    }
    const char* state_name = "   ";
    if (page.state & kMemoryAllocationCommit) {
      state_name = "COM";
    } else if (page.state & kMemoryAllocationReserve) {
      state_name = "RES";
    }
    char access_r = (page.current_protect & kMemoryProtectRead) ? 'R' : ' ';
    char access_w = IsWritableProtect(page.current_protect) ? 'W' : ' ';
    XELOGE("  {:08X}-{:08X} {:6d}p {:10d}b {} {}{}",
           heap_base_ + i * page_size_,
           heap_base_ + (i + page.region_page_count) * page_size_,
           page.region_page_count, page.region_page_count * page_size_,
           state_name, access_r, access_w);
    i += page.region_page_count - 1;
  }
  if (is_empty_span) {
    XELOGE("  {:08X}-{:08X} - {} unreserved pages)",
           heap_base_ + empty_span_start * page_size_,
           heap_base_ + (heap_size_ - 1),
           page_table_.size() - empty_span_start);
  }
}

bool BaseHeap::Save(ByteStream* stream) {
  XELOGD("Heap {:08X}-{:08X}", heap_base_, heap_base_ + (heap_size_ - 1));

  for (size_t i = 0; i < page_table_.size(); i++) {
    auto& page = page_table_[i];
    stream->Write(page.qword);
    if (!page.state) {
      // Unallocated.
      continue;
    }

    // TODO(DrChat): write compressed with snappy.
    if (page.state & kMemoryAllocationCommit) {
      void* addr = TranslateRelative(i * page_size_);

      memory::PageAccess old_access;
      memory::Protect(addr, page_size_, memory::PageAccess::kReadWrite,
                      &old_access);

      stream->Write(addr, page_size_);

      memory::Protect(addr, page_size_, old_access, nullptr);
    }
  }

  return true;
}

bool BaseHeap::Restore(ByteStream* stream) {
  XELOGD("Heap {:08X}-{:08X}", heap_base_, heap_base_ + (heap_size_ - 1));

  for (size_t i = 0; i < page_table_.size(); i++) {
    auto& page = page_table_[i];
    page.qword = stream->Read<uint64_t>();
    if (page.state & kMemoryAllocationCommit) {
      committed_page_count_++;  // hakuX-Boosted
    }
    if (!page.state) {
      // Unallocated.
      continue;
    }

    memory::PageAccess page_access = memory::PageAccess::kNoAccess;
    if ((page.current_protect & kMemoryProtectRead) &&
        IsWritableProtect(page.current_protect)) {
      page_access = memory::PageAccess::kReadWrite;
    } else if (page.current_protect & kMemoryProtectRead) {
      page_access = memory::PageAccess::kReadOnly;
    }

    // Commit the memory if it isn't already. We do not need to reserve any
    // memory, as the mapping has already taken care of that.
    if (page.state & kMemoryAllocationCommit) {
      xe::memory::AllocFixed(TranslateRelative(i * page_size_), page_size_,
                             memory::AllocationType::kCommit,
                             memory::PageAccess::kReadWrite);
    }

    // Now read into memory. We'll set R/W protection first, then set the
    // protection back to its previous state.
    // TODO(DrChat): read compressed with snappy.
    if (page.state & kMemoryAllocationCommit) {
      void* addr = TranslateRelative(i * page_size_);
      xe::memory::Protect(addr, page_size_, memory::PageAccess::kReadWrite,
                          nullptr);

      stream->Read(addr, page_size_);

      xe::memory::Protect(addr, page_size_, page_access, nullptr);
    }
  }

  RebuildFreeBlocks();

  return true;
}

void BaseHeap::RebuildFreeBlocks() {
  free_blocks_.clear();
  uint32_t run_start = UINT32_MAX;
  for (uint32_t i = 0; i < uint32_t(page_table_.size()); ++i) {
    if (page_table_[i].state == 0) {
      if (run_start == UINT32_MAX) {
        run_start = i;
      }
    } else {
      if (run_start != UINT32_MAX) {
        free_blocks_[run_start] = i - run_start;
        run_start = UINT32_MAX;
      }
    }
  }
  if (run_start != UINT32_MAX) {
    free_blocks_[run_start] = uint32_t(page_table_.size()) - run_start;
  }
}

void BaseHeap::RemoveFreeBlock(uint32_t start_page, uint32_t page_count) {
  if (free_blocks_.empty()) {
    return;
  }

  // Find the free block that contains the allocated range.
  auto it = free_blocks_.upper_bound(start_page);
  if (it != free_blocks_.begin()) {
    --it;
  }

  // Verify the block actually contains our range.
  uint32_t block_start = it->first;
  uint32_t block_count = it->second;
  uint32_t block_end = block_start + block_count;
  assert_true(start_page >= block_start &&
              start_page + page_count <= block_end);

  free_blocks_.erase(it);

  // Insert remnant before the allocated range.
  if (block_start < start_page) {
    free_blocks_[block_start] = start_page - block_start;
  }

  // Insert remnant after the allocated range.
  uint32_t alloc_end = start_page + page_count;
  if (alloc_end < block_end) {
    free_blocks_[alloc_end] = block_end - alloc_end;
  }
}

void BaseHeap::InsertFreeBlock(uint32_t start_page, uint32_t page_count) {
  uint32_t new_start = start_page;
  uint32_t new_count = page_count;

  // Try to merge with block immediately after.
  auto it_after = free_blocks_.find(start_page + page_count);
  if (it_after != free_blocks_.end()) {
    new_count += it_after->second;
    free_blocks_.erase(it_after);
  }

  // Try to merge with block immediately before.
  auto it_at = free_blocks_.lower_bound(start_page);
  if (it_at != free_blocks_.begin()) {
    auto it_before = std::prev(it_at);
    if (it_before->first + it_before->second == start_page) {
      new_start = it_before->first;
      new_count += it_before->second;
      free_blocks_.erase(it_before);
    }
  }

  free_blocks_[new_start] = new_count;
}

void BaseHeap::Reset() {
  // TODO(DrChat): protect pages.
  std::memset(page_table_.data(), 0, sizeof(PageEntry) * page_table_.size());
  unreserved_page_count_ = uint32_t(page_table_.size());
  committed_page_count_ = 0;  // hakuX-Boosted
  // TODO(Triang3l): Remove access callbacks from pages if this is a physical
  // memory heap.

  // Re-initialize free block tracker.
  free_blocks_.clear();
  free_blocks_[0] = uint32_t(page_table_.size());
}

bool BaseHeap::Alloc(uint32_t size, uint32_t alignment,
                     uint32_t allocation_type, uint32_t protect, bool top_down,
                     uint32_t* out_address) {
  *out_address = 0;
  size = xe::round_up(size, page_size_);
  alignment = xe::round_up(alignment, page_size_);

  // Exclude the top 240MB of the v40000000 heap (64KB guest pages) from
  // general allocation to protect the thread stack region
  // (0x70000000-0x7F000000)
  uint32_t heap_virtual_guest_offset = 0;
  if (heap_type_ == HeapType::kGuestVirtual && page_size_ == 0x10000) {
    heap_virtual_guest_offset = 0x0F000000;
  }

  uint32_t low_address = heap_base_;
  uint32_t high_address =
      heap_base_ + (heap_size_ - 1) - heap_virtual_guest_offset;
  return AllocRange(low_address, high_address, size, alignment, allocation_type,
                    protect, top_down, out_address);
}

bool BaseHeap::AllocFixed(uint32_t base_address, uint32_t size,
                          uint32_t alignment, uint32_t allocation_type,
                          uint32_t protect) {
  alignment = xe::round_up(alignment, page_size_);
  size = xe::align(size, alignment);
  uint32_t page_count = get_page_count(size, page_size_);
  uint32_t start_page_number = (base_address - heap_base_) / page_size_;
  uint32_t end_page_number = start_page_number + page_count - 1;
  if (start_page_number >= page_table_.size() ||
      end_page_number > page_table_.size()) {
    XELOGE("BaseHeap::AllocFixed passed out of range address range");
    return false;
  }

  auto global_lock = global_critical_region_.Acquire();

  // - If we are reserving, the entire range must not be already reserved.
  // - If we are committing it's ok for pages within the range to already be
  //   committed.
  const bool is_pure_reserve = allocation_type == kMemoryAllocationReserve;
  for (uint32_t page_number = start_page_number; page_number <= end_page_number;
       ++page_number) {
    uint32_t state = page_table_[page_number].state;
    if ((allocation_type == kMemoryAllocationReserve) && state) {
      // Already reserved.
      XELOGE(
          "BaseHeap::AllocFixed attempting to reserve an already reserved "
          "range");
      return false;
    }
    if ((allocation_type == kMemoryAllocationCommit) &&
        !(state & kMemoryAllocationReserve)) {
      // Attempting a commit-only op on an unreserved page.
      // This may be OK.
      XELOGW("BaseHeap::AllocFixed attempting commit on unreserved page");
      allocation_type |= kMemoryAllocationReserve;
      break;
    }
  }

  // Allocate from host.
  if (allocation_type == kMemoryAllocationReserve) {
    // Reserve is not needed, as we are mapped already.
  } else {
    if (!ShouldSkipHostCommit(*this)) {
      auto alloc_type = (allocation_type & kMemoryAllocationCommit)
                            ? xe::memory::AllocationType::kCommit
                            : xe::memory::AllocationType::kReserve;
      void* result = xe::memory::AllocFixed(
          TranslateRelative(start_page_number * page_size_),
          page_count * page_size_, alloc_type, ToPageAccess(protect));
      if (!result) {
        XELOGE("BaseHeap::AllocFixed failed to alloc range from host");
        return false;
      }

      if (cvars::scribble_heap && IsWritableProtect(protect)) {
        RandomizeMemory(result, page_count * page_size_);
      }
    } else if (cvars::scribble_heap && IsWritableProtect(protect)) {
      RandomizeMemory(TranslateRelative(start_page_number * page_size_),
                      page_count * page_size_);
    }
  }

  // Set page state.
  bool had_free_pages = false;
  for (uint32_t page_number = start_page_number; page_number <= end_page_number;
       ++page_number) {
    auto& page_entry = page_table_[page_number];
    if (allocation_type & kMemoryAllocationReserve) {
      // Region is based on reservation.
      page_entry.base_address = start_page_number;
      page_entry.region_page_count = page_count;
    }
    page_entry.allocation_protect = protect;
    page_entry.current_protect = protect;
    if (!(page_entry.state & kMemoryAllocationReserve)) {
      had_free_pages = true;
      unreserved_page_count_--;
    }
    // hakuX-Boosted: committed_page_count_ follows the commit bit.
    if (page_entry.state & kMemoryAllocationCommit) {
      committed_page_count_--;
    }
    if (allocation_type & kMemoryAllocationCommit) {
      committed_page_count_++;
    }
    page_entry.state = kMemoryAllocationReserve | allocation_type;
  }

  // Update free block tracker if any pages transitioned from free.
  if (had_free_pages) {
    if (is_pure_reserve) {
      // Pure reserve: validation confirmed all pages were free, so the range
      // is within a single coalesced free block.
      RemoveFreeBlock(start_page_number, page_count);
    } else {
      // Mixed state (commit upgraded to reserve+commit): pages may span
      // multiple free blocks, rebuild from page_table_.
      RebuildFreeBlocks();
    }
  }

  return true;
}
template <typename T>
static inline T QuickMod(T value, uint32_t modv) {
  if (xe::is_pow2(modv)) {
    return value & (modv - 1);
  } else {
    return value % modv;
  }
}

bool BaseHeap::AllocRange(uint32_t low_address, uint32_t high_address,
                          uint32_t size, uint32_t alignment,
                          uint32_t allocation_type, uint32_t protect,
                          bool top_down, uint32_t* out_address) {
  *out_address = 0;

  alignment = xe::round_up(alignment, page_size_);
  uint32_t page_count = get_page_count(size, page_size_);
  low_address = std::max(heap_base_, xe::align(low_address, alignment));
  high_address = std::min(heap_base_ + (heap_size_ - 1),
                          xe::align(high_address, alignment));

  uint32_t low_page_number = (low_address - heap_base_) >> page_size_shift_;
  uint32_t high_page_number = (high_address - heap_base_) >> page_size_shift_;
  low_page_number = std::min(uint32_t(page_table_.size()) - 1, low_page_number);
  high_page_number =
      std::min(uint32_t(page_table_.size()) - 1, high_page_number);

  if (page_count > (high_page_number - low_page_number)) {
    XELOGE("BaseHeap::Alloc page count too big for requested range");
    return false;
  }

  auto global_lock = global_critical_region_.Acquire();

  // Find a free page range using the free block tracker.
  // The base page must match the requested alignment.
  uint32_t start_page_number = UINT_MAX;
  uint32_t end_page_number = UINT_MAX;
  uint32_t page_scan_stride = alignment >> page_size_shift_;

  if (top_down) {
    // Search free blocks from high addresses downward.
    // Find the first block that could overlap our range.
    auto it = free_blocks_.upper_bound(high_page_number);
    while (it != free_blocks_.begin()) {
      --it;
      uint32_t block_start = it->first;
      uint32_t block_count = it->second;
      uint32_t block_end = block_start + block_count;

      // Block is entirely below our search range — stop.
      if (block_end <= low_page_number) {
        break;
      }

      // Skip blocks too small to possibly fit.
      if (block_count < page_count) {
        continue;
      }

      // Compute the highest aligned start within this block and range.
      // high_page_number is exclusive and rounded down to the stride, so
      // the top stride of pages is never returned.
      uint32_t high_aligned =
          high_page_number - QuickMod(high_page_number, page_scan_stride);
      uint32_t usable_end = std::min(block_end, high_aligned);
      if (usable_end < page_count) {
        continue;
      }
      uint32_t latest_start = usable_end - page_count;
      // Align down to stride.
      latest_start -= QuickMod(latest_start, page_scan_stride);
      uint32_t usable_start = std::max(block_start, low_page_number);
      if (latest_start >= usable_start &&
          latest_start + page_count <= block_end) {
        start_page_number = latest_start;
        end_page_number = latest_start + page_count - 1;
        break;
      }
    }
  } else {
    // Search free blocks from low addresses upward.
    auto it = free_blocks_.lower_bound(low_page_number);
    // Check if the previous block extends into our range.
    if (it != free_blocks_.begin()) {
      auto prev = std::prev(it);
      if (prev->first + prev->second > low_page_number) {
        it = prev;
      }
    }
    for (; it != free_blocks_.end(); ++it) {
      uint32_t block_start = it->first;
      uint32_t block_count = it->second;
      uint32_t block_end = block_start + block_count;

      // Block is entirely above our search range — stop.
      if (block_start > high_page_number) {
        break;
      }

      // Skip blocks too small to possibly fit.
      if (block_count < page_count) {
        continue;
      }

      // Compute the lowest aligned start within this block and range.
      // high_page_number is treated as exclusive — the page at
      // high_page_number itself is never returned.
      uint32_t earliest = std::max(block_start, low_page_number);
      uint32_t aligned_start = xe::round_up(earliest, page_scan_stride, false);
      if (aligned_start + page_count <= block_end &&
          aligned_start + page_count <= high_page_number) {
        start_page_number = aligned_start;
        end_page_number = aligned_start + page_count - 1;
        break;
      }
    }
  }

  if (start_page_number == UINT_MAX || end_page_number == UINT_MAX) {
    // Out of memory.
    XELOGE("BaseHeap::Alloc failed to find contiguous range");
    // assert_always("Heap exhausted!");
    return false;
  }

  // Update free block tracker.
  RemoveFreeBlock(start_page_number, page_count);

  // Allocate from host.
  if (allocation_type == kMemoryAllocationReserve) {
    // Reserve is not needed, as we are mapped already.
  } else {
    if (!ShouldSkipHostCommit(*this)) {
      auto alloc_type = (allocation_type & kMemoryAllocationCommit)
                            ? xe::memory::AllocationType::kCommit
                            : xe::memory::AllocationType::kReserve;
      void* result = xe::memory::AllocFixed(
          TranslateRelative(start_page_number << page_size_shift_),
          page_count << page_size_shift_, alloc_type, ToPageAccess(protect));
      if (!result) {
        XELOGE("BaseHeap::Alloc failed to alloc range from host");
        // Restore the free block since we failed.
        InsertFreeBlock(start_page_number, page_count);
        return false;
      }

      if (cvars::scribble_heap && IsWritableProtect(protect)) {
        RandomizeMemory(result, page_count << page_size_shift_);
      }
    } else if (cvars::scribble_heap && IsWritableProtect(protect)) {
      RandomizeMemory(TranslateRelative(start_page_number << page_size_shift_),
                      page_count << page_size_shift_);
    }
  }

  // Set page state.
  for (uint32_t page_number = start_page_number; page_number <= end_page_number;
       ++page_number) {
    auto& page_entry = page_table_[page_number];
    page_entry.base_address = start_page_number;
    page_entry.region_page_count = page_count;
    page_entry.allocation_protect = protect;
    page_entry.current_protect = protect;
    page_entry.state = kMemoryAllocationReserve | allocation_type;
    unreserved_page_count_--;
    if (allocation_type & kMemoryAllocationCommit) {
      committed_page_count_++;  // hakuX-Boosted
    }
  }

  *out_address = heap_base_ + (start_page_number << page_size_shift_);
  return true;
}

bool BaseHeap::AllocSystemHeap(uint32_t size, uint32_t alignment,
                               uint32_t allocation_type, uint32_t protect,
                               bool top_down, uint32_t* out_address) {
  *out_address = 0;
  size = xe::round_up(size, page_size_);
  alignment = xe::round_up(alignment, page_size_);

  uint32_t low_address = heap_base_;
  if (heap_type_ == xe::HeapType::kGuestVirtual) {
    // Both virtual heaps are same size, so we can assume that we substract
    // constant value.
    low_address = heap_base_ + heap_size_ - 0x10000000;
  }
  uint32_t high_address = heap_base_ + (heap_size_ - 1);
  return AllocRange(low_address, high_address, size, alignment, allocation_type,
                    protect, top_down, out_address);
}

bool BaseHeap::Decommit(uint32_t address, uint32_t size) {
  uint32_t page_count = get_page_count(size, page_size_);
  uint32_t start_page_number = (address - heap_base_) / page_size_;
  uint32_t end_page_number = start_page_number + page_count - 1;
  start_page_number =
      std::min(uint32_t(page_table_.size()) - 1, start_page_number);
  end_page_number = std::min(uint32_t(page_table_.size()) - 1, end_page_number);

  auto global_lock = global_critical_region_.Acquire();

  // Release from host.
  // TODO(benvanik): find a way to actually decommit memory;
  //     mapped memory cannot be decommitted.
  /*BOOL result =
      VirtualFree(TranslateRelative(start_page_number * page_size_),
                  page_count * page_size_, MEM_DECOMMIT);
  if (!result) {
    PLOGW("BaseHeap::Decommit failed due to host VirtualFree failure");
    return false;
  }*/

  // Perform table change.
  for (uint32_t page_number = start_page_number; page_number <= end_page_number;
       ++page_number) {
    auto& page_entry = page_table_[page_number];
    if (page_entry.state & kMemoryAllocationCommit) {
      committed_page_count_--;  // hakuX-Boosted
    }
    page_entry.state &= ~kMemoryAllocationCommit;
  }

  return true;
}

bool BaseHeap::Release(uint32_t base_address, uint32_t* out_region_size) {
  auto global_lock = global_critical_region_.Acquire();

  // Given address must be a region base address.
  uint32_t base_page_number = (base_address - heap_base_) / page_size_;
  auto base_page_entry = page_table_[base_page_number];
  if (base_page_entry.base_address != base_page_number) {
    XELOGE("BaseHeap::Release failed because address is not a region start");
    return false;
  }

  if (heap_base_ == 0x00000000 && base_page_number == 0) {
    XELOGE("BaseHeap::Release: Attempt to free 0!");
    return false;
  }

  if (out_region_size) {
    *out_region_size = (base_page_entry.region_page_count * page_size_);
  }

  // Release from host not needed as mapping reserves the range for us.
  // TODO(benvanik): protect with NOACCESS?
  /*BOOL result = VirtualFree(
      TranslateRelative(base_page_number * page_size_), 0, MEM_RELEASE);
  if (!result) {
    PLOGE("BaseHeap::Release failed due to host VirtualFree failure");
    return false;
  }*/
  // Instead, we just protect it, if we can.
  if (page_size_ == xe::memory::page_size() ||
      ((base_page_entry.region_page_count * page_size_) %
               xe::memory::page_size() ==
           0 &&
       ((base_page_number * page_size_) % xe::memory::page_size() == 0))) {
    // TODO(benvanik): figure out why games are using memory after releasing
    // it. It's possible this is some virtual/physical stuff where the GPU
    // still can access it.
    if (cvars::protect_on_release && !skip_host_protect_) {
      if (!xe::memory::Protect(TranslateRelative(base_page_number * page_size_),
                               base_page_entry.region_page_count * page_size_,
                               xe::memory::PageAccess::kNoAccess, nullptr)) {
        XELOGW("BaseHeap::Release failed due to host VirtualProtect failure");
      }
    }
  }

  // Perform table change.
  uint32_t end_page_number =
      base_page_number + base_page_entry.region_page_count - 1;
  for (uint32_t page_number = base_page_number; page_number <= end_page_number;
       ++page_number) {
    auto& page_entry = page_table_[page_number];
    if (page_entry.state & kMemoryAllocationCommit) {
      committed_page_count_--;  // hakuX-Boosted
    }
    page_entry.qword = 0;
    unreserved_page_count_++;
  }

  // Insert freed block into tracker with coalescing.
  InsertFreeBlock(base_page_number, base_page_entry.region_page_count);

  return true;
}

bool BaseHeap::Protect(uint32_t address, uint32_t size, uint32_t protect,
                       uint32_t* old_protect) {
  if (!size) {
    XELOGE("BaseHeap::Protect failed due to zero size");
    return false;
  }

  // From the VirtualProtect MSDN page:
  //
  // "The region of affected pages includes all pages containing one or more
  //  bytes in the range from the lpAddress parameter to (lpAddress+dwSize).
  //  This means that a 2-byte range straddling a page boundary causes the
  //  protection attributes of both pages to be changed."
  //
  // "The access protection value can be set only on committed pages. If the
  //  state of any page in the specified region is not committed, the function
  //  fails and returns without modifying the access protection of any pages in
  //  the specified region."

  uint32_t start_page_number = (address - heap_base_) >> page_size_shift_;
  if (start_page_number >= page_table_.size()) {
    XELOGE("BaseHeap::Protect failed due to out-of-bounds base address {:08X}",
           address);
    return false;
  }
  uint32_t end_page_number =
      uint32_t((uint64_t(address) + size - 1 - heap_base_) >> page_size_shift_);
  if (end_page_number >= page_table_.size()) {
    XELOGE(
        "BaseHeap::Protect failed due to out-of-bounds range ({:08X} bytes "
        "from {:08x})",
        size, address);
    return false;
  }

  auto global_lock = global_critical_region_.Acquire();

  // Ensure all pages are in the same reserved region and all are committed.
  uint32_t first_base_address = UINT_MAX;
  for (uint32_t page_number = start_page_number; page_number <= end_page_number;
       ++page_number) {
    auto page_entry = page_table_[page_number];
    if (first_base_address == UINT_MAX) {
      first_base_address = page_entry.base_address;
    } else if (first_base_address != page_entry.base_address) {
      XELOGE("BaseHeap::Protect failed due to request spanning regions");
      return false;
    }
    if (!(page_entry.state & kMemoryAllocationCommit)) {
      XELOGE("BaseHeap::Protect failed due to uncommitted page");
      return false;
    }
  }
  uint32_t xe_page_size = static_cast<uint32_t>(xe::memory::page_size());

  uint32_t page_size_mask = xe_page_size - 1;

  // Attempt host change (hopefully won't fail).
  // We can only do this if our size matches system page granularity.
  uint32_t page_count = end_page_number - start_page_number + 1;
  bool host_offset_aligned = (host_address_offset_ & page_size_mask) == 0;
  if (skip_host_protect_) {
    // Host is pinned writable - report the tracked protection.
    if (old_protect) {
      *old_protect = page_table_[start_page_number].current_protect;
    }
  } else if (page_size_ == xe_page_size ||
             (host_offset_aligned &&
              (((page_count << page_size_shift_) & page_size_mask) == 0) &&
              (((start_page_number << page_size_shift_) & page_size_mask) ==
               0))) {
    memory::PageAccess old_protect_access;
    if (!xe::memory::Protect(
            TranslateRelative(start_page_number << page_size_shift_),
            page_count << page_size_shift_, ToPageAccess(protect),
            old_protect ? &old_protect_access : nullptr)) {
      XELOGE("BaseHeap::Protect failed due to host VirtualProtect failure");
      return false;
    }

    if (old_protect) {
      *old_protect = FromPageAccess(old_protect_access);
    }
  } else {
    // If the host page size is larger than the guest page size, align
    // protection to host pages and use the most permissive access needed by
    // any guest page in each host page to avoid over-restricting smaller guest
    // pages within a host page.
    if (page_size_ < xe_page_size) {
      uint32_t start_offset =
          host_address_offset_ + (start_page_number << page_size_shift_);
      uint32_t end_offset = host_address_offset_ +
                            ((end_page_number + 1) << page_size_shift_) - 1;

      uint32_t aligned_start_offset = start_offset & ~page_size_mask;
      uint32_t aligned_end_offset = (end_offset | page_size_mask) + 1;

      for (uint32_t host_offset = aligned_start_offset;
           host_offset < aligned_end_offset; host_offset += xe_page_size) {
        uint32_t first_guest_page = 0;
        if (host_offset > host_address_offset_) {
          first_guest_page =
              (host_offset - host_address_offset_) >> page_size_shift_;
        }
        uint32_t host_page_end = host_offset + xe_page_size - 1;
        if (host_page_end < host_address_offset_) {
          continue;
        }
        uint32_t last_guest_page =
            (host_page_end - host_address_offset_) >> page_size_shift_;
        if (last_guest_page >= page_table_.size()) {
          last_guest_page = static_cast<uint32_t>(page_table_.size()) - 1;
        }

        xe::memory::PageAccess host_access = xe::memory::PageAccess::kNoAccess;
        for (uint32_t p = first_guest_page; p <= last_guest_page; ++p) {
          uint32_t page_prot = (p >= start_page_number && p <= end_page_number)
                                   ? protect
                                   : page_table_[p].current_protect;
          xe::memory::PageAccess page_access = ToPageAccess(page_prot);
          if (page_access == xe::memory::PageAccess::kReadWrite) {
            host_access = xe::memory::PageAccess::kReadWrite;
            break;
          }
          if (page_access == xe::memory::PageAccess::kReadOnly &&
              host_access == xe::memory::PageAccess::kNoAccess) {
            host_access = xe::memory::PageAccess::kReadOnly;
          }
        }

        xe::memory::Protect(
            reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(membase_) +
                                    heap_base_ + host_offset),
            xe_page_size, host_access, nullptr);
      }

      if (old_protect) {
        *old_protect = page_table_[start_page_number].current_protect;
      }
    } else {
      XELOGW(
          "BaseHeap::Protect: unaligned to host page size; skipping mprotect");
      if (old_protect) {
        *old_protect = page_table_[start_page_number].current_protect;
      }
#if !XE_PLATFORM_MAC
      return false;
#endif
    }
  }

  // Perform table change.
  for (uint32_t page_number = start_page_number; page_number <= end_page_number;
       ++page_number) {
    auto& page_entry = page_table_[page_number];
    page_entry.current_protect = protect;
  }

  return true;
}

bool BaseHeap::QueryRegionInfo(uint32_t base_address,
                               HeapAllocationInfo* out_info) {
  uint32_t start_page_number = (base_address - heap_base_) >> page_size_shift_;
  if (start_page_number > page_table_.size()) {
    XELOGE("BaseHeap::QueryRegionInfo base page out of range");
    return false;
  }

  auto global_lock = global_critical_region_.Acquire();

  auto start_page_entry = page_table_[start_page_number];
  out_info->base_address = base_address;
  out_info->allocation_base = 0;
  out_info->allocation_protect = 0;
  out_info->region_size = 0;
  out_info->state = 0;
  out_info->protect = 0;
  if (start_page_entry.state) {
    // Committed/reserved region.
    out_info->allocation_base =
        heap_base_ + (start_page_entry.base_address << page_size_shift_);
    out_info->allocation_protect = start_page_entry.allocation_protect;
    out_info->allocation_size = start_page_entry.region_page_count
                                << page_size_shift_;
    out_info->state = start_page_entry.state;
    out_info->protect = start_page_entry.current_protect;

    // Scan forward and report the size of the region matching the initial
    // base address's attributes.
    for (uint32_t page_number = start_page_number;
         page_number <
         start_page_entry.base_address + start_page_entry.region_page_count;
         ++page_number) {
      auto page_entry = page_table_[page_number];
      if (page_entry.base_address != start_page_entry.base_address ||
          page_entry.state != start_page_entry.state ||
          page_entry.current_protect != start_page_entry.current_protect) {
        // Different region or different properties within the region; done.
        break;
      }
      out_info->region_size += page_size_;
    }
  } else {
    // Free region.
    for (uint32_t page_number = start_page_number;
         page_number < page_table_.size(); ++page_number) {
      auto page_entry = page_table_[page_number];
      if (page_entry.state) {
        // First non-free page; done with region.
        break;
      }
      out_info->region_size += page_size_;
    }
  }
  return true;
}

bool BaseHeap::QuerySize(uint32_t address, uint32_t* out_size) {
  uint32_t page_number = (address - heap_base_) >> page_size_shift_;
  if (page_number > page_table_.size()) {
    XELOGE("BaseHeap::QuerySize base page out of range");
    *out_size = 0;
    return false;
  }
  auto global_lock = global_critical_region_.Acquire();
  auto page_entry = page_table_[page_number];
  *out_size = (page_entry.region_page_count << page_size_shift_);
  return true;
}

bool BaseHeap::QueryBaseAndSize(uint32_t* in_out_address, uint32_t* out_size) {
  uint32_t page_number = (*in_out_address - heap_base_) >> page_size_shift_;
  if (page_number > page_table_.size()) {
    XELOGE("BaseHeap::QuerySize base page out of range");
    *out_size = 0;
    return false;
  }
  auto global_lock = global_critical_region_.Acquire();
  auto page_entry = page_table_[page_number];
  *in_out_address = (page_entry.base_address << page_size_shift_);
  *out_size = (page_entry.region_page_count << page_size_shift_);
  return true;
}

bool BaseHeap::QueryProtect(uint32_t address, uint32_t* out_protect) {
  uint32_t page_number = (address - heap_base_) >> page_size_shift_;
  if (page_number > page_table_.size()) {
    XELOGE("BaseHeap::QueryProtect base page out of range");
    *out_protect = 0;
    return false;
  }
  auto global_lock = global_critical_region_.Acquire();
  auto page_entry = page_table_[page_number];
  *out_protect = page_entry.current_protect;
  return true;
}

xe::memory::PageAccess BaseHeap::QueryRangeAccess(uint32_t low_address,
                                                  uint32_t high_address) {
  if (low_address > high_address || low_address < heap_base_ ||
      (high_address - heap_base_) >= heap_size_) {
    return xe::memory::PageAccess::kNoAccess;
  }
  uint32_t low_page_number = (low_address - heap_base_) >> page_size_shift_;
  uint32_t high_page_number = (high_address - heap_base_) >> page_size_shift_;
  bool all_readable = true;
  bool all_writable = true;
  {
    auto global_lock = global_critical_region_.Acquire();
    for (uint32_t i = low_page_number; i <= high_page_number; ++i) {
      uint32_t page_protect = page_table_[i].current_protect;
      if (!(page_protect & kMemoryProtectRead)) {
        // hakuX-Boosted: one unreadable page settles the answer (no access),
        // so stop reading the table. The GPU's upload path asks this for
        // every range it copies.
        all_readable = false;
        break;
      }
      // Check if page is writable in any form (Write or WriteCombine)
      if (!(page_protect & kMemoryProtectWrite) &&
          !(page_protect & kMemoryProtectWriteCombine)) {
        all_writable = false;
      }
    }
  }
  if (all_readable && all_writable) {
    return xe::memory::PageAccess::kReadWrite;
  } else if (all_readable) {
    return xe::memory::PageAccess::kReadOnly;
  } else {
    return xe::memory::PageAccess::kNoAccess;
  }
}

VirtualHeap::VirtualHeap() = default;

VirtualHeap::~VirtualHeap() = default;

void VirtualHeap::Initialize(Memory* memory, uint8_t* membase,
                             HeapType heap_type, uint32_t heap_base,
                             uint32_t heap_size, uint32_t page_size) {
  BaseHeap::Initialize(memory, membase, heap_type, heap_base, heap_size,
                       page_size);
}

PhysicalHeap::PhysicalHeap() : parent_heap_(nullptr) {}

PhysicalHeap::~PhysicalHeap() = default;

void PhysicalHeap::Initialize(Memory* memory, uint8_t* membase,
                              HeapType heap_type, uint32_t heap_base,
                              uint32_t heap_size, uint32_t page_size,
                              VirtualHeap* parent_heap) {
  uint32_t host_address_offset;
  if (heap_base >= 0xE0000000 &&
      xe::memory::allocation_granularity() > 0x1000) {
    host_address_offset = 0x1000;
  } else {
    host_address_offset = 0;
  }

  BaseHeap::Initialize(memory, membase, heap_type, heap_base, heap_size,
                       page_size, host_address_offset);
  parent_heap_ = parent_heap;

  // The physical base offset (host_address_offset) must be a multiple of
  // page_size. Otherwise, aligned parent allocations become misaligned after
  // translation back to virtual addresses (parent_address + heap_base_ -
  // GetPhysicalAddress(heap_base_) loses alignment).
  xenia_assert(host_address_offset % page_size == 0);

  system_page_size_ = uint32_t(xe::memory::page_size());
  xenia_assert(xe::is_pow2(system_page_size_));
  system_page_shift_ = xe::log2_floor(system_page_size_);

  system_page_count_ =
      (size_t(heap_size_) + host_address_offset + (system_page_size_ - 1)) /
      system_page_size_;
  system_page_flags_.resize((system_page_count_ + 63) / 64);
}

bool PhysicalHeap::Alloc(uint32_t size, uint32_t alignment,
                         uint32_t allocation_type, uint32_t protect,
                         bool top_down, uint32_t* out_address) {
  *out_address = 0;

  // Default top-down. Since parent heap is bottom-up this prevents
  // collisions.
  top_down = true;

  // Adjust alignment size our page size differs from the parent.
  size = xe::round_up(size, page_size_);
  alignment = xe::round_up(alignment, page_size_);

  auto global_lock = global_critical_region_.Acquire();

  // Allocate from parent heap (gets our physical address in 0-512mb).
  uint32_t parent_heap_start = GetPhysicalAddress(heap_base_);
  uint32_t parent_heap_end = GetPhysicalAddress(heap_base_ + (heap_size_ - 1));
  uint32_t parent_address;
  if (!parent_heap_->AllocRange(parent_heap_start, parent_heap_end, size,
                                alignment, allocation_type, protect, top_down,
                                &parent_address)) {
    XELOGE(
        "PhysicalHeap::Alloc unable to alloc physical memory in parent heap "
        "(requested {} bytes, parent free {}/{} pages)",
        size, parent_heap_->unreserved_page_count(),
        parent_heap_->total_page_count());
    return false;
  }

  // Given the address we've reserved in the parent heap, pin that here.
  // Shouldn't be possible for it to be allocated already.
  const uint32_t address = heap_base_ + parent_address - parent_heap_start;
  // Enforce physical-address alignment (what offset heaps like 0xE0000000
  // actually care about — guest virtual addresses cannot preserve alignment
  // through the physical-offset translation). See issue #954.
  if (GetPhysicalAddress(address) % alignment != 0) {
    XELOGE(
        "PhysicalHeap::Alloc physical address {:08X} misaligned "
        "(alignment {:08X})",
        GetPhysicalAddress(address), alignment);
    parent_heap_->Release(parent_address);
    return false;
  }
  if (!BaseHeap::AllocFixed(address, size, alignment, allocation_type,
                            protect)) {
    XELOGE(
        "PhysicalHeap::Alloc unable to pin physical memory in physical heap");
    parent_heap_->Release(parent_address);
    return false;
  }
  *out_address = address;
  // hakuX-Boosted: newly committed physical memory is announced to the GPU
  // caches as changed. Release and Decommit invalidate what they free, but a
  // draw that still points at the freed pages has the Vulkan shared memory
  // mark them valid again without copying them ("skipped upload of N
  // decommitted page(s)", vulkan_shared_memory.cc), and nothing took that
  // back when the guest allocated the same pages for something else: with no
  // watch on them its writes were never seen and the old contents were drawn
  // for ever. Fable II's attract video showed it (2026-11-12): the chroma of
  // every other frame came from the Lionhead logo video that had used those
  // pages first, with green where that was empty.
  if (allocation_type & kMemoryAllocationCommit) {
    TriggerCallbacks(std::move(global_lock), address, size, true, true, false,
                     true);
  }
  return true;
}

bool PhysicalHeap::AllocFixed(uint32_t base_address, uint32_t size,
                              uint32_t alignment, uint32_t allocation_type,
                              uint32_t protect) {
  // Adjust alignment size our page size differs from the parent.
  size = xe::round_up(size, page_size_);
  alignment = xe::round_up(alignment, page_size_);

  auto global_lock = global_critical_region_.Acquire();

  // Allocate from parent heap (gets our physical address in 0-512mb).
  // NOTE: this can potentially overwrite heap contents if there are already
  // committed pages in the requested physical range.
  // TODO(benvanik): flag for ensure-not-committed?
  uint32_t parent_base_address = GetPhysicalAddress(base_address);
  if (!parent_heap_->AllocFixed(parent_base_address, size, alignment,
                                allocation_type, protect)) {
    XELOGE(
        "PhysicalHeap::AllocFixed unable to alloc physical memory in parent "
        "heap");
    return false;
  }

  // Given the address we've reserved in the parent heap, pin that here.
  // Shouldn't be possible for it to be allocated already.
  const uint32_t address =
      heap_base_ + parent_base_address - GetPhysicalAddress(heap_base_);
  if (GetPhysicalAddress(address) % alignment != 0) {
    XELOGE(
        "PhysicalHeap::AllocFixed physical address {:08X} misaligned "
        "(alignment {:08X})",
        GetPhysicalAddress(address), alignment);
    parent_heap_->Release(parent_base_address);
    return false;
  }
  if (!BaseHeap::AllocFixed(address, size, alignment, allocation_type,
                            protect)) {
    XELOGE(
        "PhysicalHeap::AllocFixed unable to pin physical memory in physical "
        "heap");
    parent_heap_->Release(parent_base_address);
    return false;
  }

  // hakuX-Boosted: as in Alloc above.
  if (allocation_type & kMemoryAllocationCommit) {
    TriggerCallbacks(std::move(global_lock), address, size, true, true, false,
                     true);
  }
  return true;
}

bool PhysicalHeap::AllocRange(uint32_t low_address, uint32_t high_address,
                              uint32_t size, uint32_t alignment,
                              uint32_t allocation_type, uint32_t protect,
                              bool top_down, uint32_t* out_address) {
  *out_address = 0;

  // Adjust alignment size our page size differs from the parent.
  size = xe::round_up(size, page_size_);
  alignment = xe::round_up(alignment, page_size_);

  auto global_lock = global_critical_region_.Acquire();

  // Allocate from parent heap (gets our physical address in 0-512mb).
  low_address = std::max(heap_base_, low_address);
  high_address = std::min(heap_base_ + (heap_size_ - 1), high_address);
  uint32_t parent_low_address = GetPhysicalAddress(low_address);
  uint32_t parent_high_address = GetPhysicalAddress(high_address);
  uint32_t parent_address;
  if (!parent_heap_->AllocRange(parent_low_address, parent_high_address, size,
                                alignment, allocation_type, protect, top_down,
                                &parent_address)) {
    XELOGE(
        "PhysicalHeap::AllocRange unable to alloc physical memory in parent "
        "heap (requested {} bytes, parent free {}/{} pages)",
        size, parent_heap_->unreserved_page_count(),
        parent_heap_->total_page_count());
    return false;
  }
  // Given the address we've reserved in the parent heap, pin that here.
  // Shouldn't be possible for it to be allocated already.
  const uint32_t address =
      heap_base_ + parent_address - GetPhysicalAddress(heap_base_);
  if (GetPhysicalAddress(address) % alignment != 0) {
    XELOGE(
        "PhysicalHeap::AllocRange physical address {:08X} misaligned "
        "(alignment {:08X})",
        GetPhysicalAddress(address), alignment);
    parent_heap_->Release(parent_address);
    return false;
  }
  if (!BaseHeap::AllocFixed(address, size, alignment, allocation_type,
                            protect)) {
    XELOGE(
        "PhysicalHeap::AllocRange unable to pin physical memory in physical "
        "heap");
    parent_heap_->Release(parent_address);
    return false;
  }
  *out_address = address;
  // hakuX-Boosted: as in Alloc above.
  if (allocation_type & kMemoryAllocationCommit) {
    TriggerCallbacks(std::move(global_lock), address, size, true, true, false,
                     true);
  }
  return true;
}

bool PhysicalHeap::AllocSystemHeap(uint32_t size, uint32_t alignment,
                                   uint32_t allocation_type, uint32_t protect,
                                   bool top_down, uint32_t* out_address) {
  return Alloc(size, alignment, allocation_type, protect, top_down,
               out_address);
}

bool PhysicalHeap::Decommit(uint32_t address, uint32_t size) {
  auto global_lock = global_critical_region_.Acquire();

  uint32_t parent_address = GetPhysicalAddress(address);
  if (!parent_heap_->Decommit(parent_address, size)) {
    XELOGE("PhysicalHeap::Decommit failed due to parent heap failure");
    return false;
  }

  // Not caring about the contents anymore.
  TriggerCallbacks(std::move(global_lock), address, size, true, true, true,
                   true);

  return BaseHeap::Decommit(address, size);
}

bool PhysicalHeap::Release(uint32_t base_address, uint32_t* out_region_size) {
  auto global_lock = global_critical_region_.Acquire();

  uint32_t parent_base_address = GetPhysicalAddress(base_address);
  if (!parent_heap_->Release(parent_base_address, out_region_size)) {
    XELOGE("PhysicalHeap::Release failed due to parent heap failure");
    return false;
  }

  // Must invalidate here because the range being released may be reused in
  // another mapping of physical memory - but callback flags are set in each
  // heap separately (https://github.com/xenia-project/xenia/issues/1559 -
  // dynamic vertices in 4D5307F2 start screen and menu allocated in 0xA0000000
  // at addresses that overlap intro video textures in 0xE0000000, with the
  // state of the allocator as of February 24th, 2020). If memory is invalidated
  // in Alloc instead, Alloc won't be aware of callbacks enabled in other heaps,
  // thus callback handlers will keep considering this range valid forever.
  uint32_t region_size;
  if (QuerySize(base_address, &region_size)) {
    TriggerCallbacks(std::move(global_lock), base_address, region_size, true,
                     true, true, true);
  }

  return BaseHeap::Release(base_address, out_region_size);
}

bool PhysicalHeap::Protect(uint32_t address, uint32_t size, uint32_t protect,
                           uint32_t* old_protect) {
  auto global_lock = global_critical_region_.Acquire();

  // hakuX-Boosted: counted for the memory_watch_log line, with how many of
  // the requests ask for what every page already has (those are the calls a
  // table check could skip).
  if (xe::memory::watch_stats_enabled() && size && address >= heap_base_) {
    uint32_t first_page = (address - heap_base_) >> page_size_shift_;
    uint32_t last_page =
        uint32_t((uint64_t(address) + size - 1 - heap_base_) >>
                 page_size_shift_);
    bool unchanged = last_page < page_table_.size();
    for (uint32_t i = first_page; unchanged && i <= last_page; ++i) {
      unchanged = page_table_[i].current_protect == protect;
    }
    xe::memory::WatchCounters& counters = xe::memory::watch_counters();
    counters.guest_protect_calls.fetch_add(1, std::memory_order_relaxed);
    if (unchanged) {
      counters.guest_protect_unchanged.fetch_add(1, std::memory_order_relaxed);
    }
  }

  // Only invalidate if making writable again, for simplicity - not when simply
  // marking some range as immutable, for instance. The guest is announcing a
  // write rather than reacting to a fault, so invalidate even with no watch
  // armed: a range that was read-only when it was last uploaded never got one,
  // and would otherwise stay stale for as long as the guest keeps it read-only
  // outside of its own writes.
  if (IsWritableProtect(protect)) {
    TriggerCallbacks(std::move(global_lock), address, size, true, true, false,
                     true);
  }

  if (!parent_heap_->Protect(GetPhysicalAddress(address), size, protect,
                             old_protect)) {
    XELOGE("PhysicalHeap::Protect failed due to parent heap failure");
    return false;
  }

  return BaseHeap::Protect(address, size, protect);
}

void PhysicalHeap::EnableAccessCallbacks(uint32_t physical_address,
                                         uint32_t length,
                                         bool enable_invalidation_notifications,
                                         bool enable_data_providers) {
  if (!enable_invalidation_notifications && !enable_data_providers) {
    return;
  }
  uint32_t physical_address_offset = GetPhysicalAddress(heap_base_);
  if (physical_address < physical_address_offset) {
    if (physical_address_offset - physical_address >= length) {
      return;
    }
    length -= physical_address_offset - physical_address;
    physical_address = physical_address_offset;
  }
  uint32_t heap_relative_address = physical_address - physical_address_offset;
  if (heap_relative_address >= heap_size_) {
    return;
  }
  length = std::min(length, heap_size_ - heap_relative_address);
  if (length == 0) {
    return;
  }

  uint32_t system_page_first =
      (heap_relative_address + host_address_offset()) >> system_page_shift_;
  swcache::PrefetchL1(&system_page_flags_[system_page_first >> 6]);
  uint32_t system_page_last =
      (heap_relative_address + length - 1 + host_address_offset()) >>
      system_page_shift_;
  system_page_last = std::min(system_page_last, system_page_count_ - 1);
  assert_true(system_page_first <= system_page_last);

  // Update callback flags for system pages and make their protection stricter
  // if needed.
  xe::memory::PageAccess protect_access =
      enable_data_providers ? xe::memory::PageAccess::kNoAccess
                            : xe::memory::PageAccess::kReadOnly;

  auto global_lock = global_critical_region_.Acquire();

  // hakuX-Boosted: arming ahead (memory_watch_arm_ahead_kb). If any page of
  // a write-watch request is not watched yet, a host call is about to be
  // made; widen the range to the surrounding block so that call covers it
  // all, and later requests inside the block find their pages watched and
  // make no call. The pages outside the request become ordinary watches (the
  // callbacks may fire for pages no cache cares about, which the interface
  // allows), marked as armed ahead so a fault on one can be told apart.
  const uint32_t requested_first = system_page_first;
  const uint32_t requested_last = system_page_last;
  if (enable_invalidation_notifications && !enable_data_providers &&
      cvars::memory_watch_arm_ahead_kb) {
    uint32_t ahead_bytes =
        std::min(cvars::memory_watch_arm_ahead_kb, uint32_t(4096)) * 1024;
    uint32_t ahead_pages = ahead_bytes >> system_page_shift_;
    if (ahead_pages > 1) {
      ahead_pages = uint32_t(1) << xe::log2_floor(ahead_pages);
      bool any_unwatched = false;
      for (uint32_t i = system_page_first >> 6;
           i <= (system_page_last >> 6) && !any_unwatched; ++i) {
        uint64_t unwatched = ~system_page_flags_[i].notify_on_invalidation;
        if (i == (system_page_first >> 6)) {
          unwatched &= ~((uint64_t(1) << (system_page_first & 63)) - 1);
        }
        if (i == (system_page_last >> 6) && (system_page_last & 63) != 63) {
          unwatched &= (uint64_t(1) << ((system_page_last & 63) + 1)) - 1;
        }
        any_unwatched = unwatched != 0;
      }
      if (any_unwatched) {
        system_page_first &= ~(ahead_pages - 1);
        system_page_last = std::min(system_page_last | (ahead_pages - 1),
                                    system_page_count_ - 1);
      }
    }
  }

  if (enable_invalidation_notifications) {
    if (enable_data_providers) {
      if (kernel_write_watch_) {
        // hakuX-Boosted: with kernel write-protection the write watch and
        // the read watch are two different protections on the page, so each
        // is armed by its own pass.
        EnableAccessCallbacksInner<true, false>(
            system_page_first, system_page_last,
            xe::memory::PageAccess::kReadOnly, requested_first, requested_last);
        EnableAccessCallbacksInner<false, true>(
            system_page_first, system_page_last, protect_access,
            requested_first, requested_last);
      } else {
        EnableAccessCallbacksInner<true, true>(
            system_page_first, system_page_last, protect_access,
            requested_first, requested_last);
      }
    } else {
      EnableAccessCallbacksInner<true, false>(
          system_page_first, system_page_last, protect_access, requested_first,
          requested_last);
    }
  } else {
    EnableAccessCallbacksInner<false, true>(system_page_first, system_page_last,
                                            protect_access, requested_first,
                                            requested_last);
  }
}

// hakuX-Boosted: one host call that arms a run of system pages.
void PhysicalHeap::WatchHostProtect(uint32_t system_page_first,
                                    uint32_t system_page_last,
                                    xe::memory::PageAccess access) {
  uint8_t* base =
      membase_ + heap_base_ + (size_t(system_page_first) << system_page_shift_);
  size_t length = size_t(system_page_last - system_page_first + 1)
                  << system_page_shift_;
  if (kernel_write_watch_ && access == xe::memory::PageAccess::kReadOnly) {
    if (xe::memory::WriteWatchProtect(base, length, true)) {
      return;
    }
    // The watch must still be armed, so use mprotect, and remember that from
    // now on some pages of this view are protected that way.
    if (!kernel_write_watch_mixed_) {
      kernel_write_watch_mixed_ = true;
      XELOGW(
          "PhysicalHeap {:08X}: userfaultfd write-protect failed, this view "
          "now mixes it with mprotect",
          heap_base_);
    }
  }
  xe::memory::Protect(base, length, access);
}

// hakuX-Boosted: lifts kernel write-protection from a run of system pages.
// One ioctl, safe in the fault handler. Pages that were not protected are
// left as they are, so it can be given a whole range.
void PhysicalHeap::WatchHostKernelUnprotect(uint32_t system_page_first,
                                            uint32_t system_page_last) {
  xe::memory::WriteWatchProtect(
      membase_ + heap_base_ + (size_t(system_page_first) << system_page_shift_),
      size_t(system_page_last - system_page_first + 1) << system_page_shift_,
      false);
}

template <bool enable_invalidation_notifications, bool enable_data_providers>
XE_NOINLINE void PhysicalHeap::EnableAccessCallbacksInner(
    const uint32_t system_page_first, const uint32_t system_page_last,
    xe::memory::PageAccess protect_access, const uint32_t requested_first,
    const uint32_t requested_last) XE_RESTRICT {
  uint32_t protect_system_page_first = UINT32_MAX;
  // hakuX-Boosted: the run of pages to protect in one host call is
  // [protect_system_page_first, protect_system_page_last]. Without
  // memory_watch_bridge_runs a run ends at the first page that needs no
  // protecting, as before. With it the run carries on across pages whose host
  // protection is already what the call would set, so the call is harmless
  // for them, and ends only at a page the call would change wrongly.
  uint32_t protect_system_page_last = 0;
  uint32_t run_pages_needed = 0;
  const bool bridge_runs = cvars::memory_watch_bridge_runs;
  // Write watches by userfaultfd in this call (never the read watches).
  const bool kernel_watch =
      kernel_write_watch_ &&
      protect_access == xe::memory::PageAccess::kReadOnly;
  const uint32_t ahead_spurious_limit =
      cvars::memory_watch_arm_ahead_spurious_limit;
  const bool count_stats = xe::memory::watch_stats_enabled();
  uint32_t stat_calls = 0, stat_pages = 0, stat_bridged = 0, stat_ahead = 0;
  auto flush_run = [&]() {
    WatchHostProtect(protect_system_page_first, protect_system_page_last,
                     protect_access);
    uint32_t run_pages =
        protect_system_page_last - protect_system_page_first + 1;
    ++stat_calls;
    stat_pages += run_pages;
    stat_bridged += run_pages - run_pages_needed;
    protect_system_page_first = UINT32_MAX;
    run_pages_needed = 0;
  };

  SystemPageFlagsBlock* XE_RESTRICT sys_page_flags = system_page_flags_.data();

  // chrispy: a lot of time is spent in this loop, and i think some of the work
  // may be avoidable and repetitive profiling shows quite a bit of time spent
  // in this loop, but very little spent actually calling Protect
  uint32_t i = system_page_first;
  for (; i <= system_page_last; ++i) {
    // Check if need to enable callbacks for the page and raise its protection.
    //
    // If enabling invalidation notifications:
    // - Page writable and not watched for changes yet - protect and enable
    //   invalidation notifications.
    // - Page seen as writable by the guest, but only needs data providers -
    //   just set the bits to enable invalidation notifications (already has
    //   even stricter protection than needed).
    // - Page not writable as requested by the game - don't do anything (need
    //   real access violations here).
    // If enabling data providers:
    // - Page accessible (either read/write or read-only) and didn't need data
    //   providers initially - protect and enable data providers.
    // - Otherwise - do nothing.
    //
    // It's safe not to await data provider completion here before protecting as
    // this never makes protection lighter, so it can't interfere with page
    // faults that await data providers.
    //
    // Enabling data providers doesn't need to be deferred - providers will be
    // polled for the last time without releasing the lock.
    SystemPageFlagsBlock& page_flags_block = sys_page_flags[i >> 6];

#if XE_ARCH_AMD64 == 1
    // x86 modulus shift
    uint64_t page_flags_bit = uint64_t(1) << i;
#else
    uint64_t page_flags_bit = uint64_t(1) << (i & 63);
#endif

    uint32_t guest_page_number = SystemPagenumToGuestPagenum(i);
    if (guest_page_number >= page_table_.size()) {
      XELOGE(
          "Access callback page OOB: system_page={} guest_page={} "
          "offset=0x{:X}",
          i, guest_page_number, host_address_offset());
      assert_always();
    }
    xe::memory::PageAccess current_page_access = SystemPageGuestAccess(i);
    bool protect_system_page = false;
    // Don't do anything with inaccessible pages - don't protect, don't enable
    // callbacks - because real access violations are needed there. And don't
    // enable invalidation notifications for read-only pages for the same
    // reason.
    // hakuX-Boosted: a page outside the request is here only to be armed
    // ahead, unless its block has had too many wasted faults.
    const bool ahead_page = i < requested_first || i > requested_last;
    if (current_page_access != xe::memory::PageAccess::kNoAccess) {
      if constexpr (enable_invalidation_notifications) {
        if (current_page_access != xe::memory::PageAccess::kReadOnly) {
          if ((page_flags_block.notify_on_invalidation & page_flags_bit) == 0) {
            if (!ahead_page ||
                page_flags_block.ahead_spurious < ahead_spurious_limit) {
              page_flags_block.notify_on_invalidation |= page_flags_bit;
              if (ahead_page) {
                page_flags_block.armed_ahead |= page_flags_bit;
                ++stat_ahead;
              }
              // A read-watched page is already protected no-access, stricter
              // than read-only, so don't loosen it here.
              // hakuX-Boosted: kernel write-protection is a separate bit
              // that loosens nothing, and is what must stop the write once
              // the read watch has gone, so it is set regardless.
              if ((page_flags_block.notify_on_read & page_flags_bit) == 0 ||
                  kernel_watch) {
                protect_system_page = true;
              }
            }
          } else if (!ahead_page) {
            // hakuX-Boosted: watched already, and now asked for.
            page_flags_block.armed_ahead &= ~page_flags_bit;
          }
        }
      }
      if constexpr (enable_data_providers) {
        // Read watches protect the page no-access, so an accessible page not
        // yet read-watched needs protecting.
        if ((page_flags_block.notify_on_read & page_flags_bit) == 0) {
          protect_system_page = true;
          page_flags_block.notify_on_read |= page_flags_bit;
        }
      }
    }
    if (protect_system_page) {
      if (protect_system_page_first == UINT32_MAX) {
        protect_system_page_first = i;
      }
      protect_system_page_last = i;
      ++run_pages_needed;
    } else {
      if (protect_system_page_first != UINT32_MAX) {
        // hakuX-Boosted: may the open run cross this page? Only if the host
        // protection the call sets is the one the page has now.
        bool can_bridge = false;
        if (bridge_runs) {
          const bool write_watched =
              (page_flags_block.notify_on_invalidation & page_flags_bit) != 0;
          const bool read_watched =
              (page_flags_block.notify_on_read & page_flags_bit) != 0;
          if (kernel_watch) {
            // Write-protected by the kernel exactly when write-watched.
            can_bridge = write_watched;
          } else if (protect_access == xe::memory::PageAccess::kReadOnly) {
            // Read-only on the host for certain: a page the guest holds
            // read-write that has a write watch and no read watch (which
            // would have it at no access). A page the guest itself holds
            // read-only should be read-only on the host too, but that rests
            // on the guest's protection calls and not on this code, so the
            // run does not cross it.
            can_bridge =
                !read_watched && write_watched &&
                current_page_access == xe::memory::PageAccess::kReadWrite;
          } else {
            // No access on the host for certain only under a read watch (a
            // page the guest has released may still be accessible).
            can_bridge = read_watched;
          }
        }
        if (!can_bridge) {
          flush_run();
        }
      }
    }
  }

  if (protect_system_page_first != UINT32_MAX) {
    flush_run();
  }

  if (count_stats) {
    xe::memory::WatchCounters& counters = xe::memory::watch_counters();
    if (stat_calls) {
      counters.arm_calls.fetch_add(stat_calls, std::memory_order_relaxed);
      counters.arm_pages.fetch_add(stat_pages, std::memory_order_relaxed);
      counters.arm_bridged_pages.fetch_add(stat_bridged,
                                           std::memory_order_relaxed);
    }
    if (stat_ahead) {
      counters.arm_ahead_pages.fetch_add(stat_ahead, std::memory_order_relaxed);
    }
  }
}
bool PhysicalHeap::TriggerCallbacks(
    global_unique_lock_type global_lock_locked_once, uint32_t virtual_address,
    uint32_t length, bool is_write, bool unwatch_exact_range, bool unprotect,
    bool invalidate_unwatched, bool from_fault) {
  // hakuX-Boosted: counters only; relaxed atomics, safe in the fault handler.
  const bool count_stats = xe::memory::watch_stats_enabled();
  if (count_stats && !from_fault) {
    xe::memory::watch_counters().announced_triggers.fetch_add(
        1, std::memory_order_relaxed);
  }
  if (virtual_address < heap_base_) {
    if (heap_base_ - virtual_address >= length) {
      return false;
    }
    length -= heap_base_ - virtual_address;
    virtual_address = heap_base_;
  }
  uint32_t heap_relative_address = virtual_address - heap_base_;
  if (heap_relative_address >= heap_size_) {
    return false;
  }
  length = std::min(length, heap_size_ - heap_relative_address);
  if (length == 0) {
    return false;
  }

  uint32_t system_page_first =
      (heap_relative_address + host_address_offset()) >> system_page_shift_;
  uint32_t system_page_last =
      (heap_relative_address + length - 1 + host_address_offset()) >>
      system_page_shift_;
  system_page_last = std::min(system_page_last, system_page_count_ - 1);
  assert_true(system_page_first <= system_page_last);
  uint32_t block_index_first = system_page_first >> 6;
  uint32_t block_index_last = system_page_last >> 6;

  // Read watches: the first read of a no-access-armed page notifies the read
  // callbacks, then the page is downgraded and unwatched so the access
  // proceeds. A write to such a page is handled by the write path below, which
  // also clears the read watch.
  if (!is_write) {
    bool any_read_watched = false;
    for (uint32_t i = block_index_first; i <= block_index_last; ++i) {
      uint64_t block = system_page_flags_[i].notify_on_read;
      if (i == block_index_first) {
        block &= ~((uint64_t(1) << (system_page_first & 63)) - 1);
      }
      if (i == block_index_last && (system_page_last & 63) != 63) {
        block &= (uint64_t(1) << ((system_page_last & 63) + 1)) - 1;
      }
      if (block) {
        any_read_watched = true;
        break;
      }
    }
    if (!any_read_watched) {
      // No read watch here. If the guest mapping is accessible this is a race
      // with another thread that cleared the watch, so retry. If it is
      // no-access it is a genuine access violation, so propagate. Checked via
      // the page table to stay signal safe.
      bool retry_read = SystemPageGuestAccess(system_page_first) !=
                        xe::memory::PageAccess::kNoAccess;
      if (count_stats && from_fault) {
        xe::memory::WatchCounters& counters = xe::memory::watch_counters();
        (retry_read ? counters.fault_races : counters.fault_unhandled)
            .fetch_add(1, std::memory_order_relaxed);
      }
      return retry_read;
    }
    if (count_stats && from_fault) {
      xe::memory::watch_counters().fault_read_hits.fetch_add(
          1, std::memory_order_relaxed);
    }
    uint32_t physical_address_offset = GetPhysicalAddress(heap_base_);
    uint32_t physical_address_start =
        xe::sat_sub(system_page_first << system_page_shift_,
                    host_address_offset()) +
        physical_address_offset;
    uint32_t physical_length = std::min(
        xe::sat_sub(
            (system_page_last << system_page_shift_) + system_page_size_,
            host_address_offset()) +
            physical_address_offset - physical_address_start,
        heap_size_ - (physical_address_start - physical_address_offset));
    for (auto read_callback : memory_->physical_memory_read_callbacks_) {
      read_callback->first(read_callback->second, physical_address_start,
                           physical_length);
    }
    // Downgrade each read-watched page so the access proceeds. Keep it
    // read-only if it also has a write watch, otherwise restore the guest
    // protection. Then clear the read watch.
    if (unprotect) {
      uint8_t* protect_base = membase_ + heap_base_;
      for (uint32_t i = system_page_first; i <= system_page_last; ++i) {
        uint64_t bit = uint64_t(1) << (i & 63);
        SystemPageFlagsBlock& flags = system_page_flags_[i >> 6];
        if (!(flags.notify_on_read & bit)) {
          continue;
        }
        xe::memory::PageAccess guest_access = SystemPageGuestAccess(i);
        xe::memory::PageAccess target;
        if (guest_access == xe::memory::PageAccess::kNoAccess) {
          target = xe::memory::PageAccess::kNoAccess;
        } else if ((flags.notify_on_invalidation & bit) &&
                   (!kernel_write_watch_ || kernel_write_watch_mixed_)) {
          // hakuX-Boosted: not when the write watch is the kernel's
          // write-protection bit, which stays on the page whatever mprotect
          // sets here; then the guest's own protection is the target.
          target = xe::memory::PageAccess::kReadOnly;
        } else {
          target = guest_access;
        }
        xe::memory::Protect(protect_base + (i << system_page_shift_),
                            system_page_size_, target);
      }
    }
    for (uint32_t i = block_index_first; i <= block_index_last; ++i) {
      uint64_t mask = 0;
      if (i == block_index_first) {
        mask |= (uint64_t(1) << (system_page_first & 63)) - 1;
      }
      if (i == block_index_last && (system_page_last & 63) != 63) {
        mask |= ~((uint64_t(1) << ((system_page_last & 63) + 1)) - 1);
      }
      system_page_flags_[i].notify_on_read &= mask;
    }
    return true;
  }

  // Check if watching any page, whether need to call the callback at all.
  bool any_watched = false;
  for (uint32_t i = block_index_first; i <= block_index_last; ++i) {
    uint64_t block = system_page_flags_[i].notify_on_invalidation |
                     system_page_flags_[i].notify_on_read;
    if (i == block_index_first) {
      block &= ~((uint64_t(1) << (system_page_first & 63)) - 1);
    }
    if (i == block_index_last && (system_page_last & 63) != 63) {
      block &= (uint64_t(1) << ((system_page_last & 63) + 1)) - 1;
    }
    if (block) {
      any_watched = true;
      break;
    }
  }
  if (!any_watched && !invalidate_unwatched) {
    // No watches on this page — another thread already cleared them (race
    // condition between the fault firing and acquiring the lock). Return true
    // so the faulting instruction retries; the page is now unprotected and the
    // access will succeed. This is the signal-safe equivalent of the
    // QueryProtect check in the non-Linux path of
    // MMIOHandler::ExceptionCallback. If the guest doesn't permit the write
    // either, retrying it faults forever, so report it unhandled and let the
    // violation surface.
    bool retry_write = SystemPageGuestAccess(system_page_first) ==
                       xe::memory::PageAccess::kReadWrite;
    if (from_fault) {
      // hakuX-Boosted: with kernel write-protection, make sure the retry can
      // succeed. No watch flag is set on this page, so it should carry no
      // write-protection either; lifting it where there is none is a no-op,
      // and where one was left behind this stops the write faulting for
      // ever.
      if (retry_write && kernel_write_watch_) {
        WatchHostKernelUnprotect(system_page_first, system_page_last);
      }
      if (count_stats) {
        xe::memory::WatchCounters& counters = xe::memory::watch_counters();
        (retry_write ? counters.fault_races : counters.fault_unhandled)
            .fetch_add(1, std::memory_order_relaxed);
      }
    }
    return retry_write;
  }

  // hakuX-Boosted: a fault on a page that was armed ahead and never asked
  // for. It is handled like any watched page (the callbacks fire, the range
  // is unwatched), and counted against its block so arming ahead stops where
  // it keeps being wasted.
  if (from_fault) {
    SystemPageFlagsBlock& fault_block =
        system_page_flags_[system_page_first >> 6];
    bool fault_on_ahead = (fault_block.armed_ahead &
                           (uint64_t(1) << (system_page_first & 63))) != 0;
    if (fault_on_ahead && fault_block.ahead_spurious != UINT32_MAX) {
      ++fault_block.ahead_spurious;
    }
    if (count_stats) {
      xe::memory::WatchCounters& counters = xe::memory::watch_counters();
      (fault_on_ahead ? counters.fault_ahead_hits : counters.fault_watch_hits)
          .fetch_add(1, std::memory_order_relaxed);
    }
  }

  // Trigger callbacks.
  if (!unprotect) {
    // If not doing anything with protection, no point in unwatching excess
    // pages.
    unwatch_exact_range = true;
  }
  uint32_t physical_address_offset = GetPhysicalAddress(heap_base_);
  uint32_t physical_address_start =
      xe::sat_sub(system_page_first << system_page_shift_,
                  host_address_offset()) +
      physical_address_offset;
  uint32_t physical_length = std::min(
      xe::sat_sub((system_page_last << system_page_shift_) + system_page_size_,
                  host_address_offset()) +
          physical_address_offset - physical_address_start,
      heap_size_ - (physical_address_start - physical_address_offset));
  uint32_t unwatch_first = 0;
  uint32_t unwatch_last = UINT32_MAX;
  for (auto invalidation_callback :
       memory_->physical_memory_invalidation_callbacks_) {
    std::pair<uint32_t, uint32_t> callback_unwatch_range =
        invalidation_callback->first(invalidation_callback->second,
                                     physical_address_start, physical_length,
                                     unwatch_exact_range);
    if (!unwatch_exact_range) {
      unwatch_first = std::max(unwatch_first, callback_unwatch_range.first);
      unwatch_last = std::min(
          unwatch_last,
          xe::sat_add(
              callback_unwatch_range.first,
              std::max(callback_unwatch_range.second, uint32_t(1)) - 1));
    }
  }
  if (!unwatch_exact_range) {
    // Always unwatch at least the requested pages.
    unwatch_first = std::min(unwatch_first, physical_address_start);
    unwatch_last =
        std::max(unwatch_last, physical_address_start + physical_length - 1);
    // Don't unprotect too much if not caring much about the region (limit to
    // 4 MB - somewhat random, but max 1024 iterations of the page loop).
    constexpr uint32_t kMaxUnwatchExcess = 4 * 1024 * 1024;
    unwatch_first = std::max(unwatch_first,
                             physical_address_start & ~(kMaxUnwatchExcess - 1));
    unwatch_last =
        std::min(unwatch_last, (physical_address_start + physical_length - 1) |
                                   (kMaxUnwatchExcess - 1));
    // Convert to heap-relative addresses.
    unwatch_first = xe::sat_sub(unwatch_first, physical_address_offset);
    unwatch_last = xe::sat_sub(unwatch_last, physical_address_offset);
    // Clamp to the heap upper bound.
    unwatch_first = std::min(unwatch_first, heap_size_ - 1);
    unwatch_last = std::min(unwatch_last, heap_size_ - 1);
    // Convert to system pages and update the range.
    unwatch_first += host_address_offset();
    unwatch_last += host_address_offset();
    assert_true(unwatch_first <= unwatch_last);
    system_page_first = unwatch_first >> system_page_shift_;
    system_page_last = unwatch_last >> system_page_shift_;
    block_index_first = system_page_first >> 6;
    block_index_last = system_page_last >> 6;
  }

  // hakuX-Boosted: with kernel write-protection the watch on every page of
  // the range is lifted by one ioctl over the whole range, whatever the
  // caller's unprotect says and whatever the guest's protection is: the flags
  // below are cleared for all of it, and a page must never keep the
  // write-protection without its flag (the guest's own protection is
  // mprotect's and is not touched by this). The mprotect loop is then needed
  // only for read watches, or once an arming ioctl has failed.
  uint32_t stat_calls = 0, stat_pages = 0;
  bool unprotect_with_mprotect = unprotect;
  if (kernel_write_watch_) {
    bool any_write_watched = false;
    bool any_read_watched = false;
    for (uint32_t i = block_index_first; i <= block_index_last; ++i) {
      uint64_t range_bits = UINT64_MAX;
      if (i == block_index_first) {
        range_bits &= ~((uint64_t(1) << (system_page_first & 63)) - 1);
      }
      if (i == block_index_last && (system_page_last & 63) != 63) {
        range_bits &= (uint64_t(1) << ((system_page_last & 63) + 1)) - 1;
      }
      any_write_watched |=
          (system_page_flags_[i].notify_on_invalidation & range_bits) != 0;
      any_read_watched |=
          (system_page_flags_[i].notify_on_read & range_bits) != 0;
    }
    if (any_write_watched) {
      WatchHostKernelUnprotect(system_page_first, system_page_last);
      ++stat_calls;
      stat_pages += system_page_last - system_page_first + 1;
    }
    unprotect_with_mprotect =
        unprotect && (any_read_watched || kernel_write_watch_mixed_);
  }

  // Unprotect ranges that need unprotection.
  if (unprotect_with_mprotect) {
    uint8_t* protect_base = membase_ + heap_base_;
    uint32_t unprotect_system_page_first = UINT32_MAX;
    // hakuX-Boosted: as in EnableAccessCallbacksInner, the run to unprotect
    // is [first, last], and with memory_watch_bridge_runs it carries on
    // across pages that are read-write on the host already: unwatched pages
    // the guest holds read-write.
    uint32_t unprotect_system_page_last = 0;
    const bool bridge_runs = cvars::memory_watch_bridge_runs;
    auto flush_run = [&]() {
      uint32_t run_pages =
          unprotect_system_page_last - unprotect_system_page_first + 1;
      xe::memory::Protect(
          protect_base +
              (size_t(unprotect_system_page_first) << system_page_shift_),
          size_t(run_pages) << system_page_shift_,
          xe::memory::PageAccess::kReadWrite);
      ++stat_calls;
      stat_pages += run_pages;
      unprotect_system_page_first = UINT32_MAX;
    };
    for (uint32_t i = system_page_first; i <= system_page_last; ++i) {
      // Check if need to allow writing to this page. Read-watched pages are
      // unprotected here too so a write to one doesn't re-fault.
      const bool watched_page =
          ((system_page_flags_[i >> 6].notify_on_invalidation |
            system_page_flags_[i >> 6].notify_on_read) &
           (uint64_t(1) << (i & 63))) != 0;
      bool unprotect_page = watched_page;
      if (unprotect_page) {
        if (SystemPageGuestAccess(i) != xe::memory::PageAccess::kReadWrite) {
          unprotect_page = false;
        }
      }
      if (unprotect_page) {
        if (unprotect_system_page_first == UINT32_MAX) {
          unprotect_system_page_first = i;
        }
        unprotect_system_page_last = i;
      } else {
        if (unprotect_system_page_first != UINT32_MAX) {
          if (!(bridge_runs && !watched_page &&
                SystemPageGuestAccess(i) ==
                    xe::memory::PageAccess::kReadWrite)) {
            flush_run();
          }
        }
      }
    }
    if (unprotect_system_page_first != UINT32_MAX) {
      flush_run();
    }
  }
  if (count_stats && stat_calls) {
    xe::memory::WatchCounters& counters = xe::memory::watch_counters();
    counters.unwatch_calls.fetch_add(stat_calls, std::memory_order_relaxed);
    counters.unwatch_pages.fetch_add(stat_pages, std::memory_order_relaxed);
  }

  // Mark pages as not write-watched. Unprotected pages are readable and
  // writable now, so clear the read watch too.
  for (uint32_t i = block_index_first; i <= block_index_last; ++i) {
    uint64_t mask = 0;
    if (i == block_index_first) {
      mask |= (uint64_t(1) << (system_page_first & 63)) - 1;
    }
    if (i == block_index_last && (system_page_last & 63) != 63) {
      mask |= ~((uint64_t(1) << ((system_page_last & 63) + 1)) - 1);
    }
    system_page_flags_[i].notify_on_invalidation &= mask;
    system_page_flags_[i].notify_on_read &= mask;
    // hakuX-Boosted: armed_ahead is a subset of the write watches.
    system_page_flags_[i].armed_ahead &= mask;
  }

  return true;
}

uint32_t PhysicalHeap::GetPhysicalAddress(uint32_t address) const {
  assert_true(address >= heap_base_);
  address -= heap_base_;
  assert_true(address < heap_size_);
  if (heap_base_ >= 0xE0000000) {
    address += 0x1000;
  }
  return address;
}

}  // namespace xe
