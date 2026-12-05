#include "interior_station.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

#include <glm/geometric.hpp>

#include "devils_engine/utils/error.h"
#include "airlock.h"

namespace submarine_coop::interior {
namespace {
const std::array workstations{
  surface{station_id::captain, {3.218f, 1.960f, -1.28f}, {0, 0, 2.27f}, {0, -.85f, 0}},
  surface{station_id::breaker, {-1.751f, 2.00f, .95f}, {0, 0, .78f}, {0, -.74f, 0}},
  surface{station_id::status, {-1.610f, 1.745f, -1.51f}, {0, 0, .34f}, {0, -.21f, 0}},
  surface{station_id::rail, {-1.655f, 1.25f, .70f}, {0, 0, .22f}, {0, -.19f, 0}},
  surface{station_id::radio, {.30f, 1.85f, 1.724f}, {-.72f, 0, 0}, {0, -.40f, 0}},
  surface{station_id::locker, {2.15f, 1.78f, -1.720f}, {1.04f, 0, 0}, {0, -.66f, 0}},
  surface{station_id::optics, {2.23f, 2.18f, 1.34f}, {-1.52f, 0, 0}, {0, -1.14f, 0}},
  surface{station_id::engineering, {-3.43f, 1.96f, -1.72f}, {.89f, 0, 0}, {0, -.49f, 0}},
  surface{station_id::airlock, {airlock::x + airlock::half_width, 2.47f, 1.72f},
          {-2 * airlock::half_width, 0, 0}, {0, -.27f, 0}}
};

constexpr glm::vec2 sonar_origin(const sonar_view view) {
  return view == sonar_view::plan ? glm::vec2(.5f, .70f) : glm::vec2(.28f, .35f);
}

}

double sonar_height_offset(const float y, const float range) {
  const auto area = layout::sonar_profile;
  return double((sonar_origin(sonar_view::profile).y - (y - area.y) / area.h) * range);
}

glm::vec3 surface::point(const glm::vec2 uv) const { return top_left + across * uv.x + down * uv.y; }
glm::vec3 surface::normal() const { return glm::normalize(glm::cross(down, across)); }

std::optional<float> surface::distance(const glm::vec3 eye, const glm::vec3 direction) const {
  const auto outward = normal();
  const float incidence = glm::dot(outward, direction);
  if (incidence >= -.001f) return std::nullopt;
  const float t = glm::dot(top_left - eye, outward) / incidence;
  if (t <= 0) return std::nullopt;
  const auto from_corner = eye + direction * t - top_left;
  const float u = glm::dot(from_corner, across) / glm::dot(across, across);
  const float v = glm::dot(from_corner, down) / glm::dot(down, down);
  if (u < 0 || u > 1 || v < 0 || v > 1) return std::nullopt;
  return t;
}

std::span<const surface> stations() { return workstations; }

const surface& station_surface(const station_id id) {
  for (const auto& surface : workstations) {
    if (surface.id == id) return surface;
  }
  devils_engine::utils::error{}("submarine_coop interior: no surface for station {}", int(id));
}

std::string_view station_label(const station_id id) {
  switch (id) {
    case station_id::none: return "";
    case station_id::captain: return "HELM";
    case station_id::breaker: return "BREAKER";
    case station_id::status: return "STATUS";
    case station_id::rail: return "GRAB";
    case station_id::radio: return "RADIO";
    case station_id::locker: return "LOCKER";
    case station_id::optics: return "OPTICS";
    case station_id::engineering: return "ENGINEERING";
    case station_id::airlock: return "AIRLOCK";
  }
  devils_engine::utils::error{}("submarine_coop interior: unknown station {}", int(id));
}

bool rect::contains(const glm::vec2 p) const {
  return p.x >= x && p.x <= x + w && p.y >= y && p.y <= y + h;
}

glm::vec2 layout::captain_view_scale(const float aspect) {
  return {std::min(1.0f, captain_aspect / aspect), std::min(1.0f, aspect / captain_aspect)};
}

glm::vec2 layout::captain_cursor_delta(const glm::vec2 mouse_delta, const float aspect) {
  const auto scale = captain_view_scale(aspect);
  return mouse_delta / (740.0f * glm::vec2(aspect * scale.x, scale.y));
}

float layout::manual_lift_y(const float thrust) {
  const float neutral = sonar_profile.point(sonar_origin(sonar_view::profile)).y;
  const float limit = thrust >= 0 ? depth_track.y : depth_track.y + depth_track.h;
  return std::lerp(neutral, limit, std::abs(thrust));
}


namespace {
glm::dvec3 forward_axis(const cabin_motion& motion) {
  return {std::cos(motion.heading), 0, std::sin(motion.heading)};
}
glm::dvec3 right_axis(const glm::dvec3 forward) { return {-forward.z, 0, forward.x}; }
}

glm::dvec2 sonar_plan_offset(const glm::dvec3 position, const cabin_motion& motion) {
  const auto delta = position - motion.position;
  const auto forward = forward_axis(motion);
  return {glm::dot(delta, forward), glm::dot(delta, right_axis(forward))};
}

glm::vec2 sonar_point(const sonar_view view, const glm::dvec3 position, const cabin_motion& motion, const float range) {
  const auto horizontal = sonar_plan_offset(position, motion);
  const auto offset = view == sonar_view::plan
    ? glm::dvec2(horizontal.y, -horizontal.x)
    : glm::dvec2(horizontal.x, motion.position.y - position.y);
  return sonar_area(view).point(sonar_origin(view) + glm::vec2(offset / double(range)));
}

glm::dvec3 sonar_position(const sonar_view view, const glm::vec2 uv, const cabin_motion& motion, const float range) {
  const auto offset = (sonar_area(view).local(uv) - sonar_origin(view)) * range;
  const auto forward = forward_axis(motion);
  if (view == sonar_view::plan) return motion.position + right_axis(forward) * double(offset.x) - forward * double(offset.y);
  return motion.position + forward * double(offset.x) + glm::dvec3(0, sonar_height_offset(uv.y, range), 0);
}

float sonar_course(const glm::vec2 uv, const cabin_motion& motion, const float range) {
  const auto delta = sonar_position(sonar_view::plan, uv, motion, range) - motion.position;
  return glm::length(delta) < .02 ? motion.heading : float(std::atan2(delta.z, delta.x));
}

}
