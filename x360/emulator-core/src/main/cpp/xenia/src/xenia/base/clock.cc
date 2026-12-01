/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2019 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/base/clock.h"

#include <atomic>
#include <mutex>

#include "xenia/base/assert.h"
#include "xenia/base/math.h"
#include "xenia/base/mutex.h"

#if defined(_WIN32)

#include "xenia/base/platform_win.h"

#endif

DEFINE_bool(clock_no_scaling, false,
            "Disable scaling code. Time management and locking is bypassed. "
            "Guest system time is directly pulled from host.",
            "CPU");
DEFINE_bool(clock_source_raw, false,
            "On x64, Use the RDTSC instruction as the time source. Requires "
            "invariant TSC. "
            "On a64, Use the CNTVCT_EL0 register as the time source",
            "CPU");
// hakuX-Boosted: clock_lockfree_counter.
DEFINE_bool(clock_lockfree_counter, true,
            "On ARM64, compute the guest clock (mftb, KeQueryPerformanceCounter, "
            "system time) and the host uptime in milliseconds from the CPU's "
            "virtual counter (CNTVCT_EL0), with no system call and no lock. "
            "Off: clock_gettime, and a mutex shared by every thread for each "
            "guest clock read.",
            "CPU");

namespace xe {

// Time scalar applied to all time operations.
double guest_time_scalar_ = 1.0;
// Tick frequency of guest.
uint64_t guest_tick_frequency_ = Clock::host_tick_frequency_platform();
// Base FILETIME of the guest system from app start.
uint64_t guest_system_time_base_ = Clock::QueryHostSystemTime();
// Combined time and frequency ratio between host and guest.
// Split in numerator (first) and denominator (second).
// Computed by RecomputeGuestTickScalar.
std::pair<uint64_t, uint64_t> guest_tick_ratio_ = std::make_pair(1, 1);

// Native guest ticks.
uint64_t last_guest_tick_count_ = 0;
// Last sampled host tick count.
uint64_t last_host_tick_count_ = Clock::QueryHostTickCount();

using tick_mutex_type = std::mutex;

// Mutex to ensure last_host_tick_count_ and last_guest_tick_count_ are in sync
// std::mutex tick_mutex_;
static tick_mutex_type tick_mutex_;

// The guest-per-host tick ratio for a host clock of host_frequency, with the
// time scalar applied.
std::pair<uint64_t, uint64_t> GuestTickRatioFor(uint64_t host_frequency) {
  // Create a rational number with numerator (first) and denominator (second)
  auto frac = std::make_pair(guest_tick_frequency_, host_frequency);
  // Doing it this way ensures we don't mess up our frequency scaling and
  // precisely controls the precision the guest_time_scalar_ can have.
  if (guest_time_scalar_ > 1.0) {
    frac.first *= static_cast<uint64_t>(guest_time_scalar_ * 10.0);
    frac.second *= 10;
  } else {
    frac.first *= 10;
    frac.second *= static_cast<uint64_t>(10.0 / guest_time_scalar_);
  }
  // Keep this a rational calculation and reduce the fraction
  reduce_fraction(frac);
  return frac;
}

#if XE_ARCH_ARM64 && XE_CLOCK_RAW_AVAILABLE && !XE_COMPILER_MSVC
// hakuX-Boosted: clock_lockfree_counter. The guest clock as a function of the
// CPU's virtual counter: guest = guest0 + (counter - host0) * num / den. The
// anchor moves only when the ratio does (RecomputeGuestTickScalar, under
// tick_mutex_), and is published with a sequence number, so a reader takes no
// lock and makes no system call. Every thread computes the same value from
// the same counter, so the clock stays monotonic across threads, as the
// upstream accumulator is under its mutex.
// (last_guest_tick_count_ is not kept on this path: only the x64 back end
// reads it, through GetGuestTickCountPointer.)
#define XE_CLOCK_COUNTER_PATH 1
namespace {
std::atomic<uint32_t> counter_seq_{0};
std::atomic<uint64_t> counter_host0_{0};
std::atomic<uint64_t> counter_guest0_{0};
std::atomic<uint64_t> counter_num_{0};  // 0: not anchored yet
std::atomic<uint64_t> counter_den_{1};

uint64_t CounterGuestTicks(uint64_t host, uint64_t host0, uint64_t guest0,
                           uint64_t num, uint64_t den) {
  const uint64_t delta = host > host0 ? host - host0 : 0;
  // (A 64-bit product fits for years of uptime; the 128-bit division is a
  // library call.)
  uint64_t product;
  if (!__builtin_mul_overflow(delta, num, &product)) {
    return guest0 + product / den;
  }
  return guest0 + static_cast<uint64_t>(
                      static_cast<unsigned __int128>(delta) * num / den);
}

// Called with tick_mutex_ held.
void CounterReanchorLocked() {
  const uint64_t host = Clock::host_tick_count_raw();
  const uint64_t old_num = counter_num_.load(std::memory_order_relaxed);
  // Continue from where the clock is now: the old anchor's value at this
  // instant, or on first use the upstream accumulator's.
  const uint64_t guest0 =
      old_num ? CounterGuestTicks(
                    host, counter_host0_.load(std::memory_order_relaxed),
                    counter_guest0_.load(std::memory_order_relaxed), old_num,
                    counter_den_.load(std::memory_order_relaxed))
              : last_guest_tick_count_;
  const auto frac = GuestTickRatioFor(Clock::host_tick_frequency_raw());
  counter_seq_.fetch_add(1, std::memory_order_relaxed);
  std::atomic_thread_fence(std::memory_order_release);
  counter_host0_.store(host, std::memory_order_relaxed);
  counter_guest0_.store(guest0, std::memory_order_relaxed);
  counter_den_.store(frac.second, std::memory_order_relaxed);
  counter_num_.store(frac.first, std::memory_order_relaxed);
  counter_seq_.fetch_add(1, std::memory_order_release);
}

uint64_t CounterGuestTickCount() {
  for (;;) {
    const uint32_t seq = counter_seq_.load(std::memory_order_acquire);
    const uint64_t num = counter_num_.load(std::memory_order_relaxed);
    if (!num) {
      std::lock_guard<tick_mutex_type> lock(tick_mutex_);
      if (!counter_num_.load(std::memory_order_relaxed)) {
        CounterReanchorLocked();
      }
      continue;
    }
    const uint64_t host0 = counter_host0_.load(std::memory_order_relaxed);
    const uint64_t guest0 = counter_guest0_.load(std::memory_order_relaxed);
    const uint64_t den = counter_den_.load(std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_acquire);
    if ((seq & 1) || counter_seq_.load(std::memory_order_relaxed) != seq) {
      continue;
    }
    return CounterGuestTicks(Clock::host_tick_count_raw(), host0, guest0, num,
                             den);
  }
}
}  // namespace
#endif

void RecomputeGuestTickScalar() {
  auto frac = GuestTickRatioFor(Clock::QueryHostTickFrequency());

  std::lock_guard<tick_mutex_type> lock(tick_mutex_);
  guest_tick_ratio_ = frac;
#ifdef XE_CLOCK_COUNTER_PATH
  // hakuX-Boosted: clock_lockfree_counter. (Also runs with the setting off,
  // and before the settings are read; it costs nothing.)
  CounterReanchorLocked();
  // With the setting turned off in the config, last_host_tick_count_ was
  // sampled from the counter at static initialisation, before the config was
  // read: take it again from the clock the upstream path now uses.
  static bool upstream_rebased = false;
  if (!cvars::clock_lockfree_counter && !upstream_rebased) {
    upstream_rebased = true;
    last_host_tick_count_ = Clock::QueryHostTickCount();
  }
#endif
}

// Update the guest timer for all threads.
// Return a copy of the value so locking is reduced.
uint64_t UpdateGuestClock() {
#ifdef XE_CLOCK_COUNTER_PATH
  if (cvars::clock_lockfree_counter && !cvars::clock_no_scaling) {
    return CounterGuestTickCount();  // hakuX-Boosted
  }
#endif
  uint64_t host_tick_count = Clock::QueryHostTickCount();

  if (cvars::clock_no_scaling) {
    // Nothing to update, calculate on the fly
    return host_tick_count * guest_tick_ratio_.first / guest_tick_ratio_.second;
  }

  std::unique_lock<tick_mutex_type> lock(tick_mutex_, std::defer_lock);
  if (lock.try_lock()) {
    // Translate host tick count to guest tick count.
    uint64_t host_tick_delta = host_tick_count > last_host_tick_count_
                                   ? host_tick_count - last_host_tick_count_
                                   : 0;
    last_host_tick_count_ = host_tick_count;
    uint64_t guest_tick_delta =
        host_tick_delta * guest_tick_ratio_.first / guest_tick_ratio_.second;
    last_guest_tick_count_ += guest_tick_delta;
    return last_guest_tick_count_;
  } else {
    // Wait until another thread has finished updating the clock.
    lock.lock();
    return last_guest_tick_count_;
  }
}

// Offset of the current guest system file time relative to the guest base time.
inline uint64_t QueryGuestSystemTimeOffset() {
  if (cvars::clock_no_scaling) {
    return Clock::QueryHostSystemTime() - guest_system_time_base_;
  }

  auto guest_tick_count = UpdateGuestClock();

  uint64_t numerator = 10000000;  // 100ns/10MHz resolution
  uint64_t denominator = guest_tick_frequency_;
  reduce_fraction(numerator, denominator);

  return guest_tick_count * numerator / denominator;
}
uint64_t Clock::QueryHostTickFrequency() {
#if XE_CLOCK_RAW_AVAILABLE
  if (cvars::clock_source_raw
#ifdef XE_CLOCK_COUNTER_PATH
      // hakuX-Boosted: clock_lockfree_counter (the stall watchdog's kernel
      // call ring reads this twice per kernel call).
      || cvars::clock_lockfree_counter
#endif
  ) {
    return host_tick_frequency_raw();
  }
#endif
  return host_tick_frequency_platform();
}
uint64_t Clock::QueryHostTickCount() {
#if XE_CLOCK_RAW_AVAILABLE
  if (cvars::clock_source_raw
#ifdef XE_CLOCK_COUNTER_PATH
      // hakuX-Boosted: clock_lockfree_counter (the stall watchdog's kernel
      // call ring reads this twice per kernel call).
      || cvars::clock_lockfree_counter
#endif
  ) {
    return host_tick_count_raw();
  }
#endif
  return host_tick_count_platform();
}

double Clock::guest_time_scalar() { return guest_time_scalar_; }

void Clock::set_guest_time_scalar(double scalar) {
  if (cvars::clock_no_scaling) {
    return;
  }

  guest_time_scalar_ = scalar;
  RecomputeGuestTickScalar();
}

std::pair<uint64_t, uint64_t> Clock::guest_tick_ratio() {
  std::lock_guard<tick_mutex_type> lock(tick_mutex_);
  return guest_tick_ratio_;
}

uint64_t Clock::guest_tick_frequency() { return guest_tick_frequency_; }

void Clock::set_guest_tick_frequency(uint64_t frequency) {
  guest_tick_frequency_ = frequency;
  RecomputeGuestTickScalar();
}

uint64_t Clock::guest_system_time_base() { return guest_system_time_base_; }

void Clock::set_guest_system_time_base(uint64_t time_base) {
  guest_system_time_base_ = time_base;
}

uint64_t Clock::QueryGuestTickCount() {
  auto guest_tick_count = UpdateGuestClock();
  return guest_tick_count;
}

uint64_t* Clock::GetGuestTickCountPointer() { return &last_guest_tick_count_; }
uint64_t Clock::QueryGuestSystemTime() {
  if (cvars::clock_no_scaling) {
    return Clock::QueryHostSystemTime();
  }

  auto guest_system_time_offset = QueryGuestSystemTimeOffset();
  return guest_system_time_base_ + guest_system_time_offset;
}

uint64_t Clock::QueryGuestInterruptTime() {
  return Clock::QueryHostInterruptTime();
}

uint32_t Clock::QueryGuestUptimeMillis() {
  return static_cast<uint32_t>(
      std::min<uint64_t>(QueryGuestSystemTimeOffset() / 10000,
                         std::numeric_limits<uint32_t>::max()));
}

void Clock::SetGuestSystemTime(uint64_t system_time) {
  if (cvars::clock_no_scaling) {
    // Time is fixed to host time.
    return;
  }

  // Query the filetime offset to calculate a new base time.
  auto guest_system_time_offset = QueryGuestSystemTimeOffset();
  guest_system_time_base_ = system_time - guest_system_time_offset;
}

uint32_t Clock::ScaleGuestDurationMillis(uint32_t guest_ms) {
  if (cvars::clock_no_scaling) {
    return guest_ms;
  }

  constexpr uint64_t max = std::numeric_limits<uint32_t>::max();

  if (guest_ms >= max) {
    return max;
  } else if (!guest_ms) {
    return 0;
  }
  uint64_t scaled_ms = static_cast<uint64_t>(
      (static_cast<uint64_t>(guest_ms) * guest_time_scalar_));
  return static_cast<uint32_t>(std::min(scaled_ms, max));
}

int64_t Clock::ScaleGuestDurationFileTime(int64_t guest_file_time) {
  if (cvars::clock_no_scaling) {
    return static_cast<uint64_t>(guest_file_time);
  }

  if (!guest_file_time) {
    return 0;
  } else if (guest_file_time > 0) {
    // Absolute time.
    uint64_t guest_time = Clock::QueryGuestSystemTime();
    int64_t relative_time = guest_file_time - static_cast<int64_t>(guest_time);
    int64_t scaled_time =
        static_cast<int64_t>(relative_time * guest_time_scalar_);
    return static_cast<int64_t>(guest_time) + scaled_time;
  } else {
    // Relative time.
    uint64_t scaled_file_time = static_cast<uint64_t>(
        (static_cast<uint64_t>(guest_file_time) * guest_time_scalar_));
    // TODO(benvanik): check for overflow?
    return scaled_file_time;
  }
}

void Clock::ScaleGuestDurationTimeval(int32_t* tv_sec, int32_t* tv_usec) {
  if (cvars::clock_no_scaling) {
    return;
  }

  uint64_t scaled_sec = static_cast<uint64_t>(static_cast<uint64_t>(*tv_sec) *
                                              guest_time_scalar_);
  uint64_t scaled_usec = static_cast<uint64_t>(static_cast<uint64_t>(*tv_usec) *
                                               guest_time_scalar_);
  if (scaled_usec > std::numeric_limits<uint32_t>::max()) {
    uint64_t overflow_sec = scaled_usec / 1000000;
    scaled_usec -= overflow_sec * 1000000;
    scaled_sec += overflow_sec;
  }
  *tv_sec = int32_t(scaled_sec);
  *tv_usec = int32_t(scaled_usec);
}

}  // namespace xe
