#pragma once

#include "api/time.hpp"

#include <cstdint>
#include <ctime>
#include <string_view>

// Parts of minnow.time that can be tested without waiting for a clock.
namespace minnow::script {

enum class Unit : std::uint8_t { second, minute, hour, day };

// How often a text with this format changes. An error names an unknown part.
Result<Unit> finest_unit(std::string_view format);

// When the next second, minute, hour or day begins. Never too late: when the
// clocks change it may be early.
std::int64_t next_start(std::int64_t now, const std::tm &local, Unit unit);

} // namespace minnow::script
