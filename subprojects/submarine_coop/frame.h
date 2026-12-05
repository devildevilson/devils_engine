#pragma once

#include <cmath>

#include <glm/gtc/quaternion.hpp>

namespace submarine_coop {

// Axes shown to players, shared by the world physics and the boat. They form a right-handed basis:
// +X forward (world heading 000), +Y up, +Z starboard (world heading 090).
// A heading is in radians from +X towards +Z, so it grows when the boat turns to starboard.
// The renderer and the camera convert from these axes at the view boundary.

inline glm::vec3 heading_direction(const float heading) { return {std::cos(heading), 0, std::sin(heading)}; }
inline glm::dvec3 heading_direction(const double heading) { return {std::cos(heading), 0, std::sin(heading)}; }
inline float heading_of(const glm::vec3 direction) { return std::atan2(direction.z, direction.x); }
inline float heading_of(const glm::dvec3 direction) { return float(std::atan2(direction.z, direction.x)); }
inline glm::vec3 starboard_of(const glm::vec3 forward) { return {-forward.z, 0, forward.x}; }
inline glm::dvec3 starboard_of(const glm::dvec3 forward) { return {-forward.z, 0, forward.x}; }

// glm and Jolt rotate counterclockwise about +Y seen from above, opposite to a heading.
inline glm::quat heading_rotation(const float heading) { return glm::angleAxis(-heading, glm::vec3(0, 1, 0)); }
inline float heading_rate(const glm::vec3 angular_velocity) { return -angular_velocity.y; }

}
