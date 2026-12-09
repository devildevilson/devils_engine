#include "interior_station.h"

#include <algorithm>
#include <array>
#include <format>
#include <cmath>
#include <numbers>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <glm/geometric.hpp>

#include "devils_engine/bindings/data_conversion.h"
#include "devils_engine/utils/error.h"

namespace submarine_coop::interior {
namespace {
struct screens_document {
  screen_settings screens;
};

struct post_table {
  std::string text;
  std::vector<surface> faces;
  std::vector<std::string> labels;
  posts_layout layout;
};
std::optional<post_table> installed;

const post_table& table() {
  if (!installed) devils_engine::utils::error{}("submarine_coop interior: the post table is not loaded (load_cabin)");
  return *installed;
}


post_table parse_posts(const std::span<const post_spec> posts, const std::string_view text, const std::string_view source) {
  using devils_engine::utils::error;
  sol::state lua;
  const auto document = devils_engine::bindings::from_lua<screens_document>(devils_engine::bindings::tavl_to_lua(lua, text));
  post_table result;
  result.text = std::string(text);
  for (const auto& post : posts) {
    const auto id = station_by_name(post.id);
    if (!id) error{}("{}: post '{}' is not a station of the boat", source, post.id);
    if (std::ranges::any_of(result.faces, [&](const surface& face) { return face.id == *id; }))
      error{}("{}: post '{}' appears twice", source, post.id);
    const surface face{{post.top_left, post.across, post.down}, *id};
    const auto normal = glm::cross(face.down, face.across);
    if (!std::isfinite(glm::length(normal)) || glm::length(normal) < 1e-6f)
      error{}("{}: post '{}' has a degenerate face (across {}, {}, {} / down {}, {}, {})", source, post.id,
              face.across.x, face.across.y, face.across.z, face.down.x, face.down.y, face.down.z);
    if (post.label.empty()) error{}("{}: post '{}' has an empty label", source, post.id);
    result.text += std::format("\n{} {} {} {} {} {} {} {} {} {} {} {}", post.id, post.label, post.top_left.x, post.top_left.y,
                               post.top_left.z, post.across.x, post.across.y, post.across.z, post.down.x, post.down.y,
                               post.down.z, post.screen.value_or(""));
    result.faces.push_back(face);
    result.labels.push_back(post.label);
    if (post.screen) result.layout.screens.push_back({*id, *post.screen});
  }
  for (auto i = uint8_t(station_id::captain); i <= uint8_t(station_id::airlock); ++i) {
    if (std::ranges::none_of(result.faces, [&](const surface& face) { return face.id == station_id(i); }))
      error{}("{}: post '{}' is missing", source, station_name(station_id(i)));
  }
  const auto& settings = document.screens;
  if (settings.instructions_per_call == 0 || settings.commands_per_input == 0)
    error{}("{}: screens need instructions_per_call > 0 and commands_per_input > 0", source);
  result.layout.settings = settings;
  return result;
}


struct sonar_document {
  float width;
  float top;
  float plan_x;
  float profile_x;
  float rim;
  float frame_overhang;
  std::array<float, 2> plan_origin;
  std::array<float, 2> profile_origin;
};
struct depth_track_document {
  float gap;
  float inset;
  float width;
  float grip;
};
struct switches_document {
  std::array<float, 4> sonar;
  std::array<float, 4> autopilot;
};
struct keys_document {
  std::array<float, 2> reset_thrust;
  std::array<float, 2> cruise;
  std::array<float, 2> forward_scope;
  std::array<float, 2> port_mark;
  std::array<float, 2> dock;
  std::array<float, 2> radio_target;
};
struct captain_document {
  float aspect;
  uint32_t course_hold_ticks;
  sonar_document sonar;
  depth_track_document depth_track;
  switches_document switches;
  std::array<float, 4> thrust;
  std::array<float, 2> key_size;
  std::vector<std::array<float, 2>> range_keys;
  keys_document keys;
};

struct installed_layout {
  std::string text;
  captain_layout layout;
};
std::optional<installed_layout> captain;

glm::vec2 sonar_origin(const sonar_view view) {
  const auto& console = layout::console();
  return view == sonar_view::plan ? console.plan_origin : console.profile_origin;
}

captain_layout parse_captain(const std::string_view text, const std::string_view source) {
  using devils_engine::utils::error;
  sol::state lua;
  const auto doc = devils_engine::bindings::from_lua<captain_document>(devils_engine::bindings::tavl_to_lua(lua, text));
  const auto box = [&](const std::string_view name, const rect value) {
    if (!(value.w > 0 && value.h > 0 && value.x >= 0 && value.y >= 0 && value.x + value.w <= 1 && value.y + value.h <= 1))
      error{}("{}: {} ({}, {}, {}, {}) is not a rectangle inside the console", source, name, value.x, value.y, value.w, value.h);
    return value;
  };
  const auto from = [](const std::array<float, 4>& v) { return rect{v[0], v[1], v[2], v[3]}; };
  const auto key = [&](const std::string_view name, const std::array<float, 2>& corner) {
    return box(name, rect{corner[0], corner[1], doc.key_size[0], doc.key_size[1]});
  };
  if (!(doc.aspect > 0) || doc.course_hold_ticks == 0)
    error{}("{}: aspect {} and course_hold_ticks {} must be positive", source, doc.aspect, doc.course_hold_ticks);
  if (doc.range_keys.size() != sonar_ranges.size())
    error{}("{}: {} range keys for {} sonar ranges", source, doc.range_keys.size(), sonar_ranges.size());
  captain_layout result;
  result.aspect = doc.aspect;
  result.course_hold_ticks = doc.course_hold_ticks;
  const auto& sonar = doc.sonar;
  result.sonar_rim = sonar.rim;
  result.sonar_frame_overhang = sonar.frame_overhang;
  result.sonar_plan = box("sonar plan", {sonar.plan_x, sonar.top, sonar.width, sonar.width * doc.aspect});
  result.sonar_profile = box("sonar profile", {sonar.profile_x, sonar.top, sonar.width, sonar.width * doc.aspect});
  result.plan_origin = {sonar.plan_origin[0], sonar.plan_origin[1]};
  result.profile_origin = {sonar.profile_origin[0], sonar.profile_origin[1]};
  if (!(sonar.rim >= 0) || !(sonar.frame_overhang >= 0))
    error{}("{}: sonar rim {} and frame_overhang {} must not be negative", source, sonar.rim, sonar.frame_overhang);
  // The openings are where a click lands on the sonar picture (sonar_opening).
  for (const auto& [name, area] : {std::pair{"sonar plan opening", result.sonar_plan}, std::pair{"sonar profile opening", result.sonar_profile}})
    box(name, {area.x + sonar.rim, area.y + sonar.rim * doc.aspect, area.w - 2 * sonar.rim, area.h - 2 * sonar.rim * doc.aspect});
  for (const auto& [name, origin] : {std::pair{"plan_origin", result.plan_origin}, std::pair{"profile_origin", result.profile_origin}}) {
    if (!(origin.x >= 0 && origin.x <= 1 && origin.y >= 0 && origin.y <= 1))
      error{}("{}: sonar {} ({}, {}) lies outside its sonar", source, name, origin.x, origin.y);
  }
  result.sonar_switch = box("sonar switch", from(doc.switches.sonar));
  result.auto_switch = box("autopilot switch", from(doc.switches.autopilot));
  for (size_t i = 0; i < result.range_buttons.size(); ++i)
    result.range_buttons[i] = key(std::format("range key {}", i + 1), doc.range_keys[i]);
  result.reset_thrust = key("reset_thrust", doc.keys.reset_thrust);
  result.cruise = key("cruise", doc.keys.cruise);
  result.forward_scope = key("forward_scope", doc.keys.forward_scope);
  result.port_mark = key("port_mark", doc.keys.port_mark);
  result.dock = key("dock", doc.keys.dock);
  result.radio_target = key("radio_target", doc.keys.radio_target);
  result.thrust = box("thrust", from(doc.thrust));
  const auto& profile = result.sonar_profile;
  const auto& track = doc.depth_track;
  result.depth_track = box("depth track", {profile.x + profile.w + result.sonar_frame_overhang + track.gap,
                                           profile.y + track.inset, track.width, profile.h - 2 * track.inset});
  result.depth_control = box("depth control", {result.depth_track.x, result.depth_track.y - track.grip, result.depth_track.w,
                                               result.depth_track.h + 2 * track.grip});
  return result;
}

}

const captain_layout& load_captain_layout(const std::string_view tavl, const std::string_view source) {
  if (captain) {
    if (captain->text != tavl)
      devils_engine::utils::error{}("{}: a different captain layout is already installed in this process", source);
    return captain->layout;
  }
  captain = installed_layout{std::string(tavl), parse_captain(tavl, source)};
  return captain->layout;
}

const captain_layout& layout::console() {
  if (!captain) devils_engine::utils::error{}("submarine_coop interior: the captain layout is not loaded (load_captain_layout)");
  return captain->layout;
}

rect sonar_area(const sonar_view view) {
  const auto& console = layout::console();
  return view == sonar_view::plan ? console.sonar_plan : console.sonar_profile;
}

rect sonar_opening(const sonar_view view) {
  const auto& console = layout::console();
  const auto area = sonar_area(view);
  const auto x = console.sonar_rim;
  const auto y = x * console.aspect;
  return {area.x + x, area.y + y, area.w - 2 * x, area.h - 2 * y};
}

double sonar_height_offset(const float y, const float range) {
  const auto area = layout::console().sonar_profile;
  return double((sonar_origin(sonar_view::profile).y - (y - area.y) / area.h) * range);
}

posts_layout load_posts(const std::span<const post_spec> posts, const std::string_view tavl, const std::string_view source) {
  auto table = parse_posts(posts, tavl, source);
  if (installed) {
    if (installed->text != table.text)
      devils_engine::utils::error{}("{}: a different post table is already installed in this process", source);
    return installed->layout;
  }
  installed = std::move(table);
  return installed->layout;
}

std::span<const surface> stations() { return table().faces; }

const surface& station_surface(const station_id id) {
  for (const auto& surface : table().faces) {
    if (surface.id == id) return surface;
  }
  devils_engine::utils::error{}("submarine_coop interior: no surface for station {}", int(id));
}

std::string_view station_label(const station_id id) {
  if (id == station_id::none) return "";
  const auto& posts = table();
  for (size_t i = 0; i < posts.faces.size(); ++i) {
    if (posts.faces[i].id == id) return posts.labels[i];
  }
  devils_engine::utils::error{}("submarine_coop interior: unknown station {}", int(id));
}

bool rect::contains(const glm::vec2 p) const {
  return p.x >= x && p.x <= x + w && p.y >= y && p.y <= y + h;
}

glm::vec2 layout::captain_view_scale(const float aspect) {
  const float captain_aspect = console().aspect;
  return {std::min(1.0f, captain_aspect / aspect), std::min(1.0f, aspect / captain_aspect)};
}

glm::vec2 layout::captain_cursor_delta(const glm::vec2 mouse_delta, const float aspect) {
  const auto scale = captain_view_scale(aspect);
  return mouse_delta / (740.0f * glm::vec2(aspect * scale.x, scale.y));
}

float layout::manual_lift_y(const float thrust) {
  const auto& console = layout::console();
  const auto& sonar_profile = console.sonar_profile;
  const auto& depth_track = console.depth_track;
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
