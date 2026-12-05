#include "exterior_view.h"

#include <algorithm>
#include <cmath>
#include <format>

#include <glm/gtc/constants.hpp>

namespace submarine_coop {
namespace {

uint32_t lit_colour(const glm::vec3 normal, const glm::vec3 base) {
  const auto light = glm::normalize(glm::vec3(-0.3f, 0.9f, 0.45f));
  const auto colour = base * (0.38f + 0.62f * std::max(glm::dot(normal, light), 0.0f));
  return 0xff000000u | uint32_t(colour.r) | (uint32_t(colour.g) << 8u) | (uint32_t(colour.b) << 16u);
}

} // namespace

chase_camera::chase_camera(const simulation& boat, const float elevation) : boat_(boat), elevation_(elevation) {
  for (const auto& triangle : boat.hull_triangles()) {
    const auto centre = (triangle[0] + triangle[1] + triangle[2]) / 3.0f;
    auto paint = glm::vec3(190, 154, 66);
    if (centre.y < -0.75f) paint = {107, 50, 37};
    else if (centre.x > 4.15f) paint = {232, 199, 119};
    faces_.push_back({triangle, paint});
  }
  // The sail and tail make the heading readable from the chase camera. Contacts use the hull.
  append_box({-0.65f, 1.05f, -0.63f}, {1.1f, 2.18f, 0.63f}, {117, 140, 142});
  append_box({-4.85f, 0.0f, -0.13f}, {-3.55f, 1.20f, 0.13f}, {102, 125, 125});
}

chunks::controlled_view chase_camera::frame(const devils_engine::playground::camera_motion& input) {
  const auto& state = boat_.hull();
  const auto& stats = boat_.stats();
  const auto centre = chunks::absolute_position(state.position, chunk_span);
  const auto forward = state.rotation * glm::vec3(1, 0, 0);
  orbit_ = std::remainder(orbit_ + input.look_delta.x * 0.003f, glm::two_pi<float>());
  elevation_ = std::clamp(elevation_ + input.look_delta.y * 0.003f, 0.15f, 1.20f);
  const float angle = std::atan2(forward.z, forward.x) + orbit_;
  const glm::vec3 azimuth{std::cos(angle), 0, std::sin(angle)};
  const auto offset = 10.5f * (-azimuth * std::cos(elevation_) + glm::vec3(0, std::sin(elevation_), 0));
  const auto eye_offset = offset * std::max(boat_.camera_fraction(offset), 0.015f);
  const auto direction = glm::normalize(forward * 1.3f + glm::vec3(0, 0.35f, 0) - eye_offset);

  chunks::controlled_view view;
  view.eye = state.position;
  view.eye.position += glm::dvec3(eye_offset);
  chunks::rebase(view.eye, chunk_span);
  view.yaw = std::atan2(direction.z, direction.x);
  view.pitch = std::asin(std::clamp(direction.y, -1.0f, 1.0f));
  view.stream_centre = state.position.key;
  if (!stats.launched) {
    view.status = std::format("Preparing launch | {} chunks, {} colliders", stats.resident, stats.static_bodies);
  } else {
    view.status = std::format("{:.1f} m/s | Y {:.1f} m | {} colliders | {}",
        glm::length(state.linear_velocity), centre.y, stats.static_bodies,
        stats.clearance_speed < 0.15f ? "waiting for collision" :
        stats.clearance_speed < max_speed - 0.1f ? "slowing for collision" : "ready");
    view.triangles.reserve(faces_.size());
    for (const auto& [triangle, paint] : faces_) {
      const auto normal = glm::normalize(glm::cross(triangle[1] - triangle[0], triangle[2] - triangle[0]));
      view.triangles.push_back({{centre + glm::dvec3(state.rotation * triangle[0]),
                                 centre + glm::dvec3(state.rotation * triangle[1]),
                                 centre + glm::dvec3(state.rotation * triangle[2])},
                                lit_colour(state.rotation * normal, paint)});
    }
  }
  return view;
}

void chase_camera::append_box(const glm::vec3 low, const glm::vec3 high, const glm::vec3 paint) {
  const std::array<glm::vec3, 8> corners{
    low, glm::vec3(high.x, low.y, low.z), glm::vec3(high.x, high.y, low.z), glm::vec3(low.x, high.y, low.z),
    glm::vec3(low.x, low.y, high.z), glm::vec3(high.x, low.y, high.z), high, glm::vec3(low.x, high.y, high.z)};
  constexpr std::array<std::array<size_t, 4>, 6> sides{{
    {0, 3, 2, 1}, {4, 5, 6, 7}, {0, 4, 7, 3}, {1, 2, 6, 5}, {0, 1, 5, 4}, {3, 7, 6, 2}}};
  for (const auto& [a, b, c, d] : sides) {
    faces_.push_back({{corners[a], corners[b], corners[c]}, paint});
    faces_.push_back({{corners[a], corners[c], corners[d]}, paint});
  }
}

}
