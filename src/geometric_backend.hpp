#pragma once

#include <bottleneck/core.hpp>

#include <cmath>
#include <limits>

namespace bottleneck::detail {

// A rounded |x-y| can equal r even when the exact difference is larger.
// Widen r before adding it to x: cancellation can make one ulp of x+r too
// small to cover that rounding error. Test candidates against r itself.
[[nodiscard]] inline double enclosing_radius(double radius) noexcept {
  return std::nextafter(radius, std::numeric_limits<double>::infinity());
}

[[nodiscard]] bool geometric_bottleneck_within(
    const PreparedDiagram& first,
    const PreparedDiagram& second,
    double threshold,
    SolverStats* stats);

[[nodiscard]] double geometric_refined_bottleneck_distance(
    const PreparedDiagram& first,
    const PreparedDiagram& second,
    SolverStats* stats);

}  // namespace bottleneck::detail
