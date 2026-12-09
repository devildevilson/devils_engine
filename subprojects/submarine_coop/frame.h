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

// The sea's surface in the world, Y of GN09: the captain's depth counts down from it and the water head over the boat
// starts there (boat_water.h).
inline constexpr double sea_surface_y = 0;

// glm and Jolt rotate counterclockwise about +Y seen from above, opposite to a heading.
inline glm::quat heading_rotation(const float heading) { return glm::angleAxis(-heading, glm::vec3(0, 1, 0)); }
inline float heading_rate(const glm::vec3 angular_velocity) { return -angular_velocity.y; }

// The boat set's axes (boat_design.h: +Z forward, +X port, +Y up, floor at 0) turned into the axes above: a quarter turn
// about +Y keeps the handedness and the floor. The set's physics runs in its own axes; the cabin's state, the posts and
// the drawing are in these.
inline glm::vec3 cabin_from_set(const glm::vec3 p) { return {p.z, p.y, -p.x}; }
inline glm::vec3 set_from_cabin(const glm::vec3 p) { return {-p.z, p.y, p.x}; }
inline glm::quat cabin_from_set(const glm::quat rotation) {
  return glm::angleAxis(1.57079632679489661923f, glm::vec3(0, 1, 0)) * rotation;
}

}
