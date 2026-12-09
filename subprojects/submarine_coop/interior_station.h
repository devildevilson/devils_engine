#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

#include "devils_engine/utils/world_surface.h"
#include "ship.h"

namespace submarine_coop::interior {

// A post's working face: the engine surface (point, normal, ray hit with uv) and the post it belongs to.
struct surface : devils_engine::utils::world_surface {
  station_id id = station_id::none;
};

// The posts come from the boat set (face, label and screen script) and the screen settings from cabin/posts/cabin.tavl.
struct screen_binding {
  station_id post = station_id::none;
  std::string script;
};
struct screen_settings {
  uint64_t instructions_per_call = 0;
  uint32_t commands_per_input = 0;
};
struct posts_layout {
  std::vector<screen_binding> screens;
  screen_settings settings;
};
// A post of the boat set (boat_design.h post_place) in the cabin's axes.
struct post_spec {
  std::string id;
  std::string label;
  glm::vec3 top_left{0};
  glm::vec3 across{0};
  glm::vec3 down{0};
  std::optional<std::string> screen;
};
// Installs the post table for the process: the posts of the boat set and the screen settings of the cabin module
// (posts/cabin.tavl). Every post appears once; a second call must bring the same table.
posts_layout load_posts(std::span<const post_spec> posts, std::string_view screens_tavl, std::string_view source);

std::span<const surface> stations();
const surface& station_surface(station_id);
std::string_view station_label(station_id);

struct rect {
  float x, y, w, h;
  glm::vec2 centre() const { return {x + w * .5f, y + h * .5f}; }
  glm::vec2 point(glm::vec2 local) const { return glm::vec2(x, y) + glm::vec2(w, h) * local; }
  glm::vec2 local(glm::vec2 point) const { return (point - glm::vec2(x, y)) / glm::vec2(w, h); }
  bool contains(glm::vec2 point) const;
};

// The captain's console in fractions of its window (cabin/layouts/captain.tavl). The elements one clicks and the
// sonar geometry live here; the decoration around them belongs to the drawing.
struct captain_layout {
  float aspect = 1;
  uint32_t course_hold_ticks = 1;
  float sonar_rim = 0;
  float sonar_frame_overhang = 0;
  rect sonar_plan{};
  rect sonar_profile{};
  glm::vec2 plan_origin{0};
  glm::vec2 profile_origin{0};
  rect sonar_switch{};
  rect auto_switch{};
  std::array<rect, 3> range_buttons{};
  rect reset_thrust{};
  rect cruise{};
  rect forward_scope{};
  rect port_mark{};
  rect dock{};
  rect radio_target{};
  rect thrust{};
  rect depth_track{};
  rect depth_control{};
};
// Installs the console layout for the process, like load_posts.
const captain_layout& load_captain_layout(std::string_view tavl, std::string_view source);

namespace layout {
const captain_layout& console();
glm::vec2 captain_view_scale(float aspect);
glm::vec2 captain_cursor_delta(glm::vec2 mouse_delta, float aspect);
float manual_lift_y(float thrust);
inline constexpr rect scope{.08f, .25f, .43f, .53f};
inline constexpr rect turret{.55f, .36f, .37f, .46f};
inline constexpr rect optic_light{.04f, .80f, .25f, .15f};
inline constexpr rect optic_back{.76f, .80f, .20f, .15f};
inline constexpr std::array modules{
  rect{.34f, .18f, .32f, .24f}, rect{.09f, .49f, .35f, .38f}, rect{.55f, .49f, .36f, .38f}};
static_assert(modules.size() == std::tuple_size_v<decltype(breaker_box::condition)>, "one breaker area per module");
}

enum class sonar_view { plan, profile };
inline constexpr sonar_view sonar_views[]{sonar_view::plan, sonar_view::profile};
rect sonar_area(sonar_view);
rect sonar_opening(sonar_view);
// Boat-relative offset in metres along the boat's X (forward) and Z (starboard).
glm::dvec2 sonar_plan_offset(glm::dvec3 position, const cabin_motion&);
glm::vec2 sonar_point(sonar_view, glm::dvec3 position, const cabin_motion&, float range);
glm::dvec3 sonar_position(sonar_view, glm::vec2 uv, const cabin_motion&, float range);
// World height difference from the boat for a screen row of the profile view.
double sonar_height_offset(float y, float range);
float sonar_course(glm::vec2 uv, const cabin_motion&, float range);

}
