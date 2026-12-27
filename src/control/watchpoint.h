#pragma once

#include <cstdint>
#include <string>

namespace bf1vr {

/// Runs a hardware write-watch (DR0/DR7 + VEH) on `addr` (`len` in {1,2,4,8})
/// for `durationMs` (clamped 50..5000 ms), then removes all debug registers and VEH
/// before returning a formatted summary line.
std::string RunHardwareWriteWatch(uint64_t addr, uint32_t len, uint32_t durationMs);

} // namespace bf1vr
