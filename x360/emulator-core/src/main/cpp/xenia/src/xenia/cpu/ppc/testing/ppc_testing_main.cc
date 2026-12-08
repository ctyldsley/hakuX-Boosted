/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/base/console_app_main.h"
#include "xenia/base/cvar.h"
#include "xenia/base/filesystem.h"
#include "xenia/base/literals.h"
#include "xenia/base/logging.h"
#include "xenia/base/math.h"
#include "xenia/base/memory.h"
#include "xenia/base/platform.h"
#include "xenia/base/string_buffer.h"
#include "xenia/cpu/compiler/translation_stats.h"
#include "xenia/cpu/cpu_flags.h"
#include "xenia/cpu/ppc/ppc_context.h"
#include "xenia/cpu/ppc/ppc_frontend.h"
#include "xenia/cpu/processor.h"
#include "xenia/cpu/raw_module.h"

#include <chrono>
#include <unordered_set>

#if XE_ARCH_AMD64
#include "xenia/cpu/backend/x64/x64_backend.h"
#elif XE_ARCH_ARM64
#include "xenia/cpu/backend/a64/a64_backend.h"
#endif  // XE_ARCH

#if XE_COMPILER_MSVC
#include "xenia/base/platform_win.h"
#endif  // XE_COMPILER_MSVC

DECLARE_bool(log_translation_stats);  // hakuX-Boosted
DECLARE_path(log_file);

DEFINE_bool(mount_scratch, false, "Enable scratch mount", "Storage");
DEFINE_bool(mount_cache, false, "Enable cache mount", "Storage");
DEFINE_bool(mount_memory_unit, false, "Enable memory unit (MU) mount",
            "Storage");

// xenia-core's Emulator::SetupSubsystems pulls in these cvars; provide stubs
// so the test runner links without depending on xenia_main.cc.
DEFINE_string(apu, "nop", "Audio system stub for tests.", "APU");
DEFINE_string(gpu, "null", "Graphics system stub for tests.", "GPU");

DEFINE_path(test_path, "src/xenia/cpu/ppc/testing/",
            "Directory scanned for test files.", "Other");
DEFINE_path(test_bin_path, "src/xenia/cpu/ppc/testing/bin/",
            "Directory with binary outputs of the test files.", "Other");
DEFINE_path(test_skip_file, "src/xenia/cpu/ppc/testing/skip.txt",
            "File containing test case names to skip (one per line).", "Other");
DEFINE_transient_string(test_name, "", "Test suite name.", "General");
// hakuX-Boosted: one process can then run a fraction of even the largest
// suite (one file holds 15,600 tests), which is what keeps a process short
// enough under qemu with 16 KiB pages (ci/run-tests.sh, SLICES).
DEFINE_string(test_slice, "",
              "'k/n': run only the tests whose position in their suite, "
              "counting the tests that are not skipped, is k modulo n.",
              "Other");
// hakuX-Boosted: the state every test leaves behind, one line a test, so
// that two runs of the same tests with different translator settings can be
// compared (ci/run-tests.sh does). The upstream tests assert a register or
// two each; this covers everything a wrong translation could disturb.
DEFINE_path(test_state_dump, "",
            "Append one line per test to this file: its name and a hash of "
            "the integer, float, vector and flag registers and of the "
            "scratch and stack memory after it ran.",
            "Other");

namespace xe {
namespace cpu {
namespace test {

using xe::cpu::ppc::PPCContext;
using namespace xe::literals;

typedef std::vector<std::pair<std::string, std::string>> AnnotationList;

constexpr uint32_t START_ADDRESS = 0x80000000;
// hakuX-Boosted: how much of the stack below its top is cleared before a
// test and hashed after it.
constexpr uint32_t kStackDumpSize = 32 * 1024;

// Load skip list from file
std::unordered_set<std::string> LoadSkipList(
    const std::filesystem::path& skip_file_path) {
  std::unordered_set<std::string> skip_list;

  FILE* f = filesystem::OpenFile(skip_file_path, "r");
  if (!f) {
    // Skip file doesn't exist or can't be opened - that's okay
    return skip_list;
  }

  char line_buffer[BUFSIZ];
  while (fgets(line_buffer, sizeof(line_buffer), f)) {
    // Remove trailing whitespace/newline
    char* end = line_buffer + strlen(line_buffer) - 1;
    while (end >= line_buffer &&
           (*end == '\n' || *end == '\r' || *end == ' ' || *end == '\t')) {
      *end = '\0';
      --end;
    }

    // Skip empty lines and comments
    if (strlen(line_buffer) == 0 || line_buffer[0] == '#') {
      continue;
    }

    skip_list.insert(std::string(line_buffer));
  }

  fclose(f);
  return skip_list;
}

struct TestCase {
  TestCase(uint32_t address, std::string& name)
      : address(address), name(name) {}
  uint32_t address;
  std::string name;
  AnnotationList annotations;
};

class TestSuite {
 public:
  TestSuite(const std::filesystem::path& src_file_path)
      : src_file_path_(src_file_path) {
    auto name = src_file_path.filename();
    name = name.replace_extension();

    name_ = xe::path_to_utf8(name);
    map_file_path_ = std::filesystem::path(XE_SOURCE_ROOT) /
                     cvars::test_bin_path / name.replace_extension(".map");
    bin_file_path_ = std::filesystem::path(XE_SOURCE_ROOT) /
                     cvars::test_bin_path / name.replace_extension(".bin");
  }

  bool Load() {
    if (!ReadMap()) {
      XELOGE("Unable to read map for test {}", src_file_path_);
      return false;
    }
    if (!ReadAnnotations()) {
      XELOGE("Unable to read annotations for test {}", src_file_path_);
      return false;
    }
    return true;
  }

  const std::string& name() const { return name_; }
  const std::filesystem::path& src_file_path() const { return src_file_path_; }
  const std::filesystem::path& map_file_path() const { return map_file_path_; }
  const std::filesystem::path& bin_file_path() const { return bin_file_path_; }
  std::vector<TestCase>& test_cases() { return test_cases_; }

 private:
  std::string name_;
  std::filesystem::path src_file_path_;
  std::filesystem::path map_file_path_;
  std::filesystem::path bin_file_path_;
  std::vector<TestCase> test_cases_;

  TestCase* FindTestCase(const std::string_view name) {
    for (auto& test_case : test_cases_) {
      if (test_case.name == name) {
        return &test_case;
      }
    }
    return nullptr;
  }

  bool ReadMap() {
    FILE* f = filesystem::OpenFile(map_file_path_, "r");
    if (!f) {
      return false;
    }
    char line_buffer[BUFSIZ];
    while (fgets(line_buffer, sizeof(line_buffer), f)) {
      if (!strlen(line_buffer)) {
        continue;
      }
      // 0000000000000000 t test_add1\n
      char* newline = strrchr(line_buffer, '\n');
      if (newline) {
        *newline = 0;
      }
      char* t_test_ = strstr(line_buffer, " t test_");
      if (!t_test_) {
        continue;
      }
      std::string address(line_buffer, t_test_ - line_buffer);
      std::string name(t_test_ + strlen(" t test_"));
      test_cases_.emplace_back(START_ADDRESS + std::stoul(address, 0, 16),
                               name);
    }
    fclose(f);
    return true;
  }

  bool ReadAnnotations() {
    TestCase* current_test_case = nullptr;
    FILE* f = filesystem::OpenFile(src_file_path_, "r");
    if (!f) {
      return false;
    }
    char line_buffer[BUFSIZ];
    while (fgets(line_buffer, sizeof(line_buffer), f)) {
      if (!strlen(line_buffer)) {
        continue;
      }
      // Eat leading whitespace.
      char* start = line_buffer;
      while (*start == ' ') {
        ++start;
      }
      if (strncmp(start, "test_", strlen("test_")) == 0) {
        // Global test label.
        std::string label(start + strlen("test_"), strchr(start, ':'));
        current_test_case = FindTestCase(label);
        if (!current_test_case) {
          XELOGE("Test case {} not found in corresponding map for {}", label,
                 src_file_path_);
          return false;
        }
      } else if (strlen(start) > 3 && start[0] == '#' && start[1] == '_') {
        // Annotation.
        // We don't actually verify anything here.
        char* next_space = strchr(start + 3, ' ');
        if (next_space) {
          // Looks legit.
          std::string key(start + 3, next_space);
          std::string value(next_space + 1);
          while (value.find_last_of(" \t\n") == value.size() - 1) {
            value.erase(value.end() - 1);
          }
          if (!current_test_case) {
            XELOGE("Annotation outside of test case in {}", src_file_path_);
            return false;
          }
          current_test_case->annotations.emplace_back(key, value);
        }
      }
    }
    fclose(f);
    return true;
  }
};

class TestRunner {
 public:
  TestRunner() : memory_size_(64_MiB) {
    memory_.reset(new Memory());
    memory_->Initialize();
  }

  ~TestRunner() {
    thread_state_.reset();
    processor_.reset();
    memory_.reset();
  }

  bool Setup(TestSuite& suite) {
    // Reset thread state first so it can properly deinitialize with the
    // existing processor before any teardown.
    thread_state_.reset();

    if (current_suite_ != &suite) {
      // New suite: rebuild Processor/Backend/Module. Tests in the same
      // suite share the same .bin and JIT cache, so we keep them alive
      // across tests to skip the backend setup mmap/signal-handler work.
      processor_.reset();
      memory_->Reset();

      std::unique_ptr<xe::cpu::backend::Backend> backend;
#if XE_ARCH_AMD64
      if (cvars::cpu == "x64" || cvars::cpu == "any") {
        backend.reset(new xe::cpu::backend::x64::X64Backend());
      }
#elif XE_ARCH_ARM64
      if (cvars::cpu == "a64" || cvars::cpu == "any") {
        backend.reset(new xe::cpu::backend::a64::A64Backend());
      }
#endif  // XE_ARCH

      processor_.reset(new Processor(memory_.get(), nullptr));
      processor_->Setup(std::move(backend));
      processor_->set_debug_info_flags(DebugInfoFlags::kDebugInfoAll);

      auto module = std::make_unique<xe::cpu::RawModule>(processor_.get());
      if (!module->LoadFile(START_ADDRESS, suite.bin_file_path())) {
        XELOGE("Unable to load test binary {}", suite.bin_file_path());
        return false;
      }
      processor_->AddModule(std::move(module));

      // Snapshot the .bin so the same-suite path can repopulate v80000000
      // without re-reading from disk.
      bin_size_ = static_cast<uint32_t>(
          std::filesystem::file_size(suite.bin_file_path()));
      bin_cache_.assign(memory_->TranslateVirtual(START_ADDRESS),
                        memory_->TranslateVirtual(START_ADDRESS) + bin_size_);

      processor_->backend()->CommitExecutableRange(START_ADDRESS,
                                                   START_ADDRESS + 1024 * 1024);

      current_suite_ = &suite;
    } else {
      // Same suite as last test: reuse Processor/Backend. Memory::Reset
      // wipes v80000000 so restore the .bin from the cached snapshot.
      memory_->Reset();
      auto* heap = memory_->LookupHeap(START_ADDRESS);
      if (!heap->AllocFixed(START_ADDRESS, bin_size_, 0,
                            kMemoryAllocationReserve | kMemoryAllocationCommit,
                            kMemoryProtectRead | kMemoryProtectWrite)) {
        return false;
      }
      std::memcpy(memory_->TranslateVirtual(START_ADDRESS), bin_cache_.data(),
                  bin_size_);
    }

    // Add dummy space for memory.
    processor_->memory()->LookupHeap(0)->AllocFixed(
        0x10001000, 0xEFFF, 0,
        kMemoryAllocationReserve | kMemoryAllocationCommit,
        kMemoryProtectRead | kMemoryProtectWrite);

    // Simulate a thread.
    uint32_t stack_size = 64 * 1024;
    uint32_t stack_address = START_ADDRESS - stack_size;
    uint32_t pcr_address = stack_address - 0x1000;
    // hakuX-Boosted: every test starts from the same memory, so that the
    // state it leaves (DumpState) depends on the test alone and not on the
    // tests run before it. The stack grows down from stack_address; the
    // scratch area is the one allocated above.
    std::memset(memory_->TranslateVirtual(stack_address - kStackDumpSize), 0,
                kStackDumpSize);
    std::memset(memory_->TranslateVirtual(0x10001000), 0, 0xEFFF);
    thread_state_.reset(
        new ThreadState(processor_.get(), 0x100, stack_address, pcr_address));

    return true;
  }

  bool Run(TestCase& test_case) {
    // Setup test state from annotations.
    if (!SetupTestState(test_case)) {
      fprintf(stderr, "    [%s] Test setup failed\n", test_case.name.c_str());
      fflush(stderr);
      return false;
    }

#if XE_ARCH_AMD64
    // Reset MXCSR and backend flags to default FPU state before each test.
    // Without this, a previous test using VMX mode may leave FTZ/DAZ set,
    // causing subsequent scalar FPU tests to incorrectly flush denormals.
    _mm_setcsr(xe::cpu::backend::x64::DEFAULT_FPU_MXCSR);
    {
      auto* x64_backend = static_cast<xe::cpu::backend::x64::X64Backend*>(
          processor_->backend());
      auto* bctx =
          x64_backend->BackendContextForGuestContext(thread_state_->context());
      // Also drop any reservation a previous test left behind, so stwcx.
      // tests don't depend on file/test ordering.
      bctx->flags &= ~((1U << xe::cpu::backend::x64::kX64BackendMXCSRModeBit) |
                       (1U << xe::cpu::backend::x64::kX64BackendHasReserveBit));
    }
#elif XE_ARCH_ARM64
    // Reset FPCR and backend flags to default FPU state before each test.
    {
      auto* a64_backend = static_cast<xe::cpu::backend::a64::A64Backend*>(
          processor_->backend());
      auto* bctx =
          a64_backend->BackendContextForGuestContext(thread_state_->context());
      // Also drop any reservation a previous test left behind, so stwcx.
      // tests don't depend on file/test ordering.
      bctx->flags &= ~((1U << xe::cpu::backend::a64::kA64BackendFPCRModeBit) |
                       (1U << xe::cpu::backend::a64::kA64BackendHasReserveBit));
      // Explicitly reset the hardware FPCR to default FPU mode (0 = round
      // nearest, no flush-to-zero, no default-NaN). Without this, a previous
      // test that set VMX mode (FZ|DN) leaves the hardware FPCR dirty, and
      // subsequent scalar FP tests produce wrong NaN results because DN=1
      // causes ARM64 to return the default NaN instead of propagating inputs.
      a64_backend->SetGuestRoundingMode(thread_state_->context(), 0);
    }
#endif

    // Execute test.
    auto fn = processor_->ResolveFunction(test_case.address);
    if (!fn) {
      fprintf(stderr, "    [%s] Entry function not found\n",
              test_case.name.c_str());
      fflush(stderr);
      return false;
    }

    auto ctx = thread_state_->context();
    ctx->lr = 0xBCBCBCBC;
    fn->Call(thread_state_.get(), uint32_t(ctx->lr));

    // hakuX-Boosted: the whole state, for comparing two runs.
    DumpState(test_case, fn);

    // Assert test state expectations.
    bool result = CheckTestResults(test_case);
    if (!result) {
      // Also dump all disasm/etc.
      if (fn->is_guest()) {
        static_cast<xe::cpu::GuestFunction*>(fn)->debug_info()->Dump();
      }
    }

    return result;
  }

  // hakuX-Boosted: FNV-1a over a byte range.
  static uint64_t Hash(const void* data, size_t length,
                       uint64_t h = 0xCBF29CE484222325ull) {
    auto p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < length; ++i) {
      h = (h ^ p[i]) * 0x100000001B3ull;
    }
    return h;
  }

  // hakuX-Boosted: one line with the state the test left: the general
  // registers with CTR (LR is left out: the runner sets it), the float
  // registers, the vector registers, the condition, XER, FPSCR and VSCR
  // state, the scratch memory tests write to and the top 32 KiB of the stack.
  void DumpState(TestCase& test_case, Function* fn) {
    if (cvars::test_state_dump.empty()) {
      return;
    }
    // The size of the machine code the test's own function was translated
    // to: with every setting off this must not change from one build of the
    // translator to the next unless the change was meant to.
    size_t code_size = 0;
    if (fn && fn->is_guest()) {
      code_size = static_cast<GuestFunction*>(fn)->machine_code_length();
    }
    if (!state_dump_file_) {
      state_dump_file_ = filesystem::OpenFile(cvars::test_state_dump, "a");
      if (!state_dump_file_) {
        return;
      }
    }
    auto ctx = thread_state_->context();
    uint64_t gpr = Hash(ctx->r, sizeof(ctx->r));
    gpr = Hash(&ctx->ctr, sizeof(ctx->ctr), gpr);
    uint64_t fpr = Hash(ctx->f, sizeof(ctx->f));
    uint64_t vr = Hash(ctx->v, sizeof(ctx->v));
    uint64_t flags = Hash(&ctx->cr0, 32);
    flags = Hash(&ctx->xer_ca, 3, flags);
    flags = Hash(&ctx->fpscr, sizeof(ctx->fpscr), flags);
    flags = Hash(&ctx->vscr_sat, 1, flags);
    flags = Hash(&ctx->vscr_vec, sizeof(ctx->vscr_vec), flags);
    // The same without the condition register fields the ABI leaves
    // undefined when a function returns (cr0, cr1, cr5, cr6, cr7): what a
    // run with eliminate_dead_context_stores=3 must still agree on.
    uint64_t abi_flags = Hash(&ctx->cr2, 12);
    abi_flags = Hash(&ctx->xer_ca, 3, abi_flags);
    abi_flags = Hash(&ctx->fpscr, sizeof(ctx->fpscr), abi_flags);
    abi_flags = Hash(&ctx->vscr_sat, 1, abi_flags);
    abi_flags = Hash(&ctx->vscr_vec, sizeof(ctx->vscr_vec), abi_flags);
    uint64_t mem = Hash(memory_->TranslateVirtual(0x10001000), 0xEFFF);
    mem = Hash(memory_->TranslateVirtual(START_ADDRESS - 64 * 1024 -
                                         kStackDumpSize),
               kStackDumpSize, mem);
    fprintf(state_dump_file_,
            "%s gpr=%016llx fpr=%016llx vr=%016llx flags=%016llx "
            "mem=%016llx abiflags=%016llx codesize=%zu\n",
            test_case.name.c_str(), static_cast<unsigned long long>(gpr),
            static_cast<unsigned long long>(fpr),
            static_cast<unsigned long long>(vr),
            static_cast<unsigned long long>(flags),
            static_cast<unsigned long long>(mem),
            static_cast<unsigned long long>(abi_flags), code_size);
    fflush(state_dump_file_);
  }

  bool SetupTestState(TestCase& test_case) {
    auto ppc_context = thread_state_->context();
    for (auto& it : test_case.annotations) {
      if (it.first == "REGISTER_IN") {
        size_t space_pos = it.second.find(" ");
        auto reg_name = it.second.substr(0, space_pos);
        auto reg_value = it.second.substr(space_pos + 1);
        ppc_context->SetRegFromString(reg_name.c_str(), reg_value.c_str());
      } else if (it.first == "MEMORY_IN") {
        size_t space_pos = it.second.find(" ");
        auto address_str = it.second.substr(0, space_pos);
        auto bytes_str = it.second.substr(space_pos + 1);
        uint32_t address = std::strtoul(address_str.c_str(), nullptr, 16);
        auto p = memory_->TranslateVirtual(address);
        const char* c = bytes_str.c_str();
        while (*c) {
          while (*c == ' ') {
            ++c;
          }
          // Need at least two chars for a hex pair; otherwise c+=2 below
          // would jump past the null terminator into adjacent heap.
          if (!*c || !c[1]) {
            break;
          }
          char ccs[3] = {c[0], c[1], 0};
          c += 2;
          uint32_t b = std::strtoul(ccs, nullptr, 16);
          *p = static_cast<uint8_t>(b);
          ++p;
        }
      }
    }
    return true;
  }

  bool CheckTestResults(TestCase& test_case) {
    auto ppc_context = thread_state_->context();

    bool any_failed = false;
    for (auto& it : test_case.annotations) {
      if (it.first == "REGISTER_OUT") {
        size_t space_pos = it.second.find(" ");
        auto reg_name = it.second.substr(0, space_pos);
        auto reg_value = it.second.substr(space_pos + 1);
        std::string actual_value;
        if (!ppc_context->CompareRegWithString(
                reg_name.c_str(), reg_value.c_str(), actual_value)) {
          any_failed = true;
          fprintf(stderr, "    [%s] Register %s assert failed:\n",
                  test_case.name.c_str(), reg_name.c_str());
          fprintf(stderr, "      Expected: %s == %s\n", reg_name.c_str(),
                  reg_value.c_str());
          fprintf(stderr, "        Actual: %s == %s\n", reg_name.c_str(),
                  actual_value.c_str());
          fflush(stderr);
        }
      } else if (it.first == "MEMORY_OUT") {
        size_t space_pos = it.second.find(" ");
        auto address_str = it.second.substr(0, space_pos);
        auto bytes_str = it.second.substr(space_pos + 1);
        uint32_t address = std::strtoul(address_str.c_str(), nullptr, 16);
        auto p = memory_->TranslateVirtual(address);
        const char* c = bytes_str.c_str();
        bool failed = false;
        StringBuffer expecteds;
        StringBuffer actuals;
        while (*c) {
          while (*c == ' ') {
            ++c;
          }
          if (!*c || !c[1]) {
            break;
          }
          char ccs[3] = {c[0], c[1], 0};
          c += 2;
          uint32_t expected = std::strtoul(ccs, nullptr, 16);
          uint8_t actual = *p;

          expecteds.AppendFormat(" {:02X}", expected);
          actuals.AppendFormat(" {:02X}", actual);

          if (expected != actual) {
            any_failed = true;
            failed = true;
          }
          ++p;
        }
        if (failed) {
          fprintf(stderr, "    [%s] Memory %s assert failed:\n",
                  test_case.name.c_str(), address_str.c_str());
          fprintf(stderr, "      Expected:%s\n", expecteds.to_string().c_str());
          fprintf(stderr, "        Actual:%s\n", actuals.to_string().c_str());
          fflush(stderr);
        }
      }
    }
    return !any_failed;
  }

  size_t memory_size_;
  std::unique_ptr<Memory> memory_;
  std::unique_ptr<Processor> processor_;
  std::unique_ptr<ThreadState> thread_state_;

  // Reuse Processor/Backend/Module across tests in the same suite.
  TestSuite* current_suite_ = nullptr;
  std::vector<uint8_t> bin_cache_;
  uint32_t bin_size_ = 0;
  FILE* state_dump_file_ = nullptr;  // hakuX-Boosted
};

bool DiscoverTests(const std::filesystem::path& test_path,
                   std::vector<std::filesystem::path>& test_files) {
  auto file_infos = xe::filesystem::ListFiles(
      std::filesystem::path(XE_SOURCE_ROOT) / test_path);
  for (auto& file_info : file_infos) {
    if (file_info.name.extension() == ".s") {
      // Only include test files (instr_*.s), not helper files
      auto filename = file_info.name.filename().string();
      // hakuX-Boosted: the seq_ files too (sequences of instructions:
      // loops, calls, branches on flags set in another block).
      if (filename.find("instr_") == 0 || filename.find("seq_") == 0) {
        test_files.push_back(test_path / file_info.name);
      }
    }
  }
  return true;
}

#if XE_COMPILER_MSVC
int filter(unsigned int code) {
  if (code == EXCEPTION_ILLEGAL_INSTRUCTION) {
    return EXCEPTION_EXECUTE_HANDLER;
  }
  return EXCEPTION_CONTINUE_SEARCH;
}
#endif  // XE_COMPILER_MSVC

void ProtectedRunTest(TestSuite& test_suite, TestRunner& runner,
                      TestCase& test_case, int& failed_count,
                      int& passed_count) {
#if XE_COMPILER_MSVC
  try {
    if (!runner.Setup(test_suite)) {
      fprintf(stderr, "  [%s] FAILED SETUP\n", test_case.name.c_str());
      fflush(stderr);
      ++failed_count;
      return;
    }
    if (runner.Run(test_case)) {
      ++passed_count;
    } else {
      fprintf(stderr, "  [%s] FAILED\n", test_case.name.c_str());
      fflush(stderr);
      ++failed_count;
    }
  } catch (const std::exception& e) {
    fprintf(stderr, "  [%s] CRASHED (C++ exception: %s)\n",
            test_case.name.c_str(), e.what());
    fflush(stderr);
    ++failed_count;
  }
#else
  // Run directly in-process; the amortized runner makes fork-per-test
  // both expensive and impossible (cache would not survive).
  if (!runner.Setup(test_suite)) {
    fprintf(stderr, "  [%s] FAILED SETUP\n", test_case.name.c_str());
    fflush(stderr);
    ++failed_count;
    return;
  }
  if (runner.Run(test_case)) {
    ++passed_count;
  } else {
    fprintf(stderr, "  [%s] FAILED\n", test_case.name.c_str());
    fflush(stderr);
    ++failed_count;
  }
#endif  // XE_COMPILER_MSVC
}

bool RunTests(const std::vector<std::string>& test_names) {
  int result_code = 1;
  int failed_count = 0;
  int passed_count = 0;

#if XE_ARCH_AMD64
  XELOGI("Instruction feature mask {}.", cvars::x64_extension_mask);
#endif  // XE_ARCH_AMD64

  // Load skip list
  auto skip_list = LoadSkipList(cvars::test_skip_file);
  if (!skip_list.empty()) {
    fprintf(stderr, "Loaded skip list with %zu test cases to skip.\n",
            skip_list.size());
  } else {
    fprintf(stderr, "Warning: skip list is empty (path: %s)\n",
            cvars::test_skip_file.string().c_str());
  }

  // Build a set of requested test names for fast lookup
  std::unordered_set<std::string> test_name_filter(test_names.begin(),
                                                   test_names.end());

  auto test_path_root = cvars::test_path;
  std::vector<std::filesystem::path> test_files;
  if (!DiscoverTests(test_path_root, test_files)) {
    return false;
  }
  if (!test_files.size()) {
    XELOGE("No tests discovered - invalid path?");
    return false;
  }
  XELOGI("{} tests discovered.", test_files.size());
  XELOGI("");

  std::vector<TestSuite> test_suites;
  bool load_failed = false;
  for (auto& test_path : test_files) {
    TestSuite test_suite(std::filesystem::path(XE_SOURCE_ROOT) / test_path);
    if (!test_name_filter.empty() &&
        test_name_filter.find(test_suite.name()) == test_name_filter.end()) {
      continue;
    }
    if (!test_suite.Load()) {
      XELOGE("TEST SUITE {} FAILED TO LOAD", test_path);
      load_failed = true;
      continue;
    }
    test_suites.push_back(std::move(test_suite));
  }
  if (load_failed) {
    XELOGE("One or more test suites failed to load.");
  }

  XELOGI("{} tests loaded.", test_suites.size());

  // Collect all test cases across all suites, filtering out skipped tests
  std::vector<std::pair<TestSuite*, TestCase*>> all_tests;
  int skipped_count = 0;
  for (auto& test_suite : test_suites) {
    for (auto& test_case : test_suite.test_cases()) {
      if (skip_list.find(test_case.name) != skip_list.end()) {
        ++skipped_count;
        continue;
      }
      all_tests.push_back({&test_suite, &test_case});
    }
  }

  if (skipped_count > 0) {
    fprintf(stderr, "Skipped %d test cases based on skip list.\n",
            skipped_count);
  }
  fprintf(stderr, "Running %zu test suites, %zu test cases...\n",
          test_suites.size(), all_tests.size());

  auto start_time = std::chrono::steady_clock::now();

  // Run tests serially grouped by suite. The TestRunner amortizes
  // Processor/Backend/Module/JIT across tests in the same suite.
  TestRunner runner;
  int suite_index = 0;
  int suite_total = 0;
  size_t tests_done = 0;
  size_t total_tests = all_tests.size();
  for (auto& test_suite : test_suites) {
    for (auto& test_case : test_suite.test_cases()) {
      if (skip_list.find(test_case.name) == skip_list.end()) {
        ++suite_total;
        break;
      }
    }
  }
  // hakuX-Boosted: --test_slice=k/n.
  unsigned slice_index = 0;
  unsigned slice_count = 1;
  if (!cvars::test_slice.empty() &&
      (sscanf(cvars::test_slice.c_str(), "%u/%u", &slice_index,
              &slice_count) != 2 ||
       !slice_count || slice_index >= slice_count)) {
    fprintf(stderr, "bad --test_slice: %s\n", cvars::test_slice.c_str());
    return false;
  }
  for (auto& test_suite : test_suites) {
    // Collect non-skipped test cases for this suite
    std::vector<TestCase*> suite_tests;
    unsigned position = 0;
    for (auto& test_case : test_suite.test_cases()) {
      if (skip_list.find(test_case.name) == skip_list.end()) {
        if (position++ % slice_count == slice_index) {
          suite_tests.push_back(&test_case);
        }
      }
    }
    if (suite_tests.empty()) {
      continue;
    }
    ++suite_index;

    int pct =
        total_tests ? static_cast<int>(tests_done * 100 / total_tests) : 0;
    fprintf(stdout, "[%d/%d] %s (%zu tests) %d%%\n", suite_index, suite_total,
            test_suite.name().c_str(), suite_tests.size(), pct);
    fflush(stdout);
    for (size_t i = 0; i < suite_tests.size(); i++) {
      ProtectedRunTest(test_suite, runner, *suite_tests[i], failed_count,
                       passed_count);
      ++tests_done;
      if ((i + 1) % 500 == 0 && i + 1 < suite_tests.size()) {
        pct = static_cast<int>(tests_done * 100 / total_tests);
        fprintf(stdout, "  ... %zu/%zu %d%%\n", i + 1, suite_tests.size(), pct);
        fflush(stdout);
      }
    }
  }

  auto end_time = std::chrono::steady_clock::now();
  auto elapsed_sec =
      std::chrono::duration_cast<std::chrono::seconds>(end_time - start_time)
          .count();
  int minutes = static_cast<int>(elapsed_sec / 60);
  int seconds = static_cast<int>(elapsed_sec % 60);

  // hakuX-Boosted: the translator's own counters for this run.
  if (cvars::log_translation_stats) {
    fprintf(stderr, "%s",
            xe::cpu::compiler::FormatTranslationStats().c_str());
  }

  // hakuX-Boosted: the self-check modes report through the log, which this
  // runner does not show; their counters say the same thing. Any mismatch
  // fails the run.
  const uint64_t self_check_mismatches =
      xe::cpu::compiler::SelfCheckMismatches();
  fprintf(stderr, "\nSelf-check mismatches: %llu\n",
          static_cast<unsigned long long>(self_check_mismatches));
  if (self_check_mismatches) {
    ++failed_count;
  }

  fprintf(stderr, "\nTotal tests: %d\n", failed_count + passed_count);
  fprintf(stderr, "Passed: %d\n", passed_count);
  fprintf(stderr, "Failed: %d\n", failed_count);
  fprintf(stderr, "Time: %dm %ds\n", minutes, seconds);
  fflush(stderr);

  return failed_count ? false : true;
}

// hakuX-Boosted: two file mappings created under one name must not share
// their pages. The shards of these tests run at once, and their guest memory
// and code caches were named after the host tick count alone: processes that
// read the same count shared them and ran or read each other's code and data
// (wrong results in random tests and crashes, most often under qemu, whose
// counter is coarse). Checked at every start, so in every run.
static bool CheckFileMappingsArePrivate() {
#if (XE_PLATFORM_LINUX || XE_PLATFORM_MAC) && !XE_PLATFORM_ANDROID && \
    !XE_PLATFORM_xendroid
  const std::string name =
      xe::memory::UniqueFileMappingName("xenia_test_mapping");
  if (name == xe::memory::UniqueFileMappingName("xenia_test_mapping")) {
    fprintf(stderr, "Two file mappings were given the same name (%s)\n",
            name.c_str());
    return false;
  }
  constexpr size_t kLength = 0x1000;
  const auto invalid = xe::memory::kFileMappingHandleInvalid;
  auto first = xe::memory::CreateFileMappingHandle(
      name, kLength, xe::memory::PageAccess::kReadWrite, true);
  auto second = xe::memory::CreateFileMappingHandle(
      name, kLength, xe::memory::PageAccess::kReadWrite, true);
  bool ok = false;
  if (first != invalid && second != invalid) {
    auto* a = static_cast<uint8_t*>(xe::memory::MapFileView(
        first, nullptr, kLength, xe::memory::PageAccess::kReadWrite, 0));
    auto* b = static_cast<uint8_t*>(xe::memory::MapFileView(
        second, nullptr, kLength, xe::memory::PageAccess::kReadWrite, 0));
    if (a && b) {
      a[0] = 0x5A;
      ok = b[0] == 0;
    }
    if (a) {
      xe::memory::UnmapFileView(first, a, kLength);
    }
    if (b) {
      xe::memory::UnmapFileView(second, b, kLength);
    }
  }
  if (first != invalid) {
    xe::memory::CloseFileMappingHandle(first, name);
  }
  if (second != invalid) {
    xe::memory::CloseFileMappingHandle(second, name);
  }
  if (!ok) {
    fprintf(stderr,
            "Two file mappings created under one name share their pages: "
            "processes running at once would share guest memory and code\n");
  }
  return ok;
#else
  return true;
#endif
}

int main(const std::vector<std::string>& args) {
  // hakuX-Boosted: the console entry point this runner is built with does
  // not start the log, so nothing the translator logged was ever seen. With
  // --log_file it is started here (the self-check lines, and the HIR and
  // machine code of a failed test, go to it).
  if (!cvars::log_file.empty()) {
    xe::InitializeLogging("xenia-cpu-ppc-tests");
  }
  std::vector<std::string> test_names;
  // Collect test names from all positional arguments.
  // argv[0] is the program name, skip it. Also skip --flag arguments
  // since those are handled by cvar parsing.
  for (size_t i = 1; i < args.size(); ++i) {
    if (!args[i].empty() && args[i][0] != '-') {
      test_names.push_back(args[i]);
    }
  }
  // Fall back to --test_name flag if no positional args given
  if (test_names.empty() && !cvars::test_name.empty()) {
    test_names.push_back(cvars::test_name);
  }
  if (!CheckFileMappingsArePrivate()) {
    return 1;
  }
  return RunTests(test_names) ? 0 : 1;
}

}  // namespace test
}  // namespace cpu
}  // namespace xe

XE_DEFINE_CONSOLE_APP("xenia-cpu-ppc-test", xe::cpu::test::main,
                      "[test names...]", "test_name");
