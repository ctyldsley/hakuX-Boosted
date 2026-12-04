/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2021 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include <sys/time.h>

#include <algorithm>
#ifdef __APPLE__
#include <mach/mach_time.h>
#endif

#include "xenia/base/assert.h"
#include "xenia/base/clock.h"

namespace xe {

uint64_t Clock::host_tick_frequency_platform() {
#ifdef __APPLE__
  mach_timebase_info_data_t info;
  mach_timebase_info(&info);
  return (uint64_t)((1000000000ull * (uint64_t)info.denom) /
                    (uint64_t)info.numer);
#else
  // hakuX-Boosted: asked once. The resolution does not change, and this is
  // called for every QueryHostUptimeMillis (each yield and wait of the guest
  // scheduler): a clock_getres system call each time in the device profile.
  static const uint64_t frequency = [] {
    timespec res;
    int error = clock_getres(CLOCK_MONOTONIC_RAW, &res);
    assert_zero(error);
    assert_zero(res.tv_sec);  // Sub second resolution is required.

    // Convert nano seconds to hertz. Resolution is 1ns on most systems.
    return uint64_t(1000000000ull / res.tv_nsec);
  }();
  return frequency;
#endif
}

uint64_t Clock::host_tick_count_platform() {
#ifdef __APPLE__
  return mach_absolute_time();
#else
  timespec tp;
  int error = clock_gettime(CLOCK_MONOTONIC_RAW, &tp);
  assert_zero(error);

  return tp.tv_nsec + tp.tv_sec * 1000000000ull;
#endif
}

uint64_t Clock::QueryHostSystemTime() {
  // https://docs.microsoft.com/en-us/windows/win32/sysinfo/converting-a-time-t-value-to-a-file-time
  constexpr uint64_t seconds_per_day = 3600 * 24;
  // Don't forget the 89 leap days.
  constexpr uint64_t seconds_1601_to_1970 =
      ((369 * 365 + 89) * seconds_per_day);

  timeval now;
  int error = gettimeofday(&now, nullptr);
  assert_zero(error);

  // NT systems use 100ns intervals.
  return static_cast<uint64_t>(
      (static_cast<int64_t>(now.tv_sec) + seconds_1601_to_1970) * 10000000ull +
      now.tv_usec * 10);
}

uint64_t Clock::QueryHostUptimeMillis() {
#if XE_ARCH_ARM64 && XE_CLOCK_RAW_AVAILABLE && !defined(__APPLE__)
  // hakuX-Boosted: clock_lockfree_counter. Every yield and wait of the guest
  // scheduler asks this; the counter is the source CLOCK_MONOTONIC_RAW is
  // made from, read here without the vDSO call and its retry loop. Only ever
  // compared with itself (deadlines), so its different origin is harmless.
  if (cvars::clock_lockfree_counter) {
    // (Counter frequencies are whole kilohertz: 19.2 MHz, 24 MHz, 1 GHz.)
    static const uint64_t ticks_per_ms =
        std::max<uint64_t>(host_tick_frequency_raw() / 1000, 1);
    return host_tick_count_raw() / ticks_per_ms;
  }
#endif
  return host_tick_count_platform() * 1000 / host_tick_frequency_platform();
}

uint64_t Clock::QueryHostInterruptTime() { return host_tick_count_platform(); }
}  // namespace xe
