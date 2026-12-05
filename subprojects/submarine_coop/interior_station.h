#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

#include "devils_engine/utils/world_surface.h"
#include "ship.h"

namespace submarine_coop::interior {

// A post's working face: the engine surface (point, normal, ray hit with uv) and the post it belongs to.
struct surface : devils_engine::utils::world_surface {
  station_id id = station_id::none;
};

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

namespace layout {
inline constexpr float captain_aspect = 1.65f;
inline constexpr float sonar_width = .412f;
inline constexpr float sonar_rim = .0035f;
inline constexpr float sonar_frame_overhang = .018f;
inline constexpr rect sonar_plan{.042f, .124f, sonar_width, sonar_width * captain_aspect};
inline constexpr rect sonar_profile{.518f, .124f, sonar_width, sonar_width * captain_aspect};
constexpr rect captain_key(float x, float y) { return {x, y, .097f, .050f}; }
inline constexpr rect sonar_switch{.024f, .006f, .105f, .071f};
inline constexpr std::array range_buttons{captain_key(.670f, .045f), captain_key(.776f, .045f), captain_key(.882f, .045f)};
inline constexpr rect auto_switch{.024f, .904f, .105f, .071f};
inline constexpr rect reset_thrust = captain_key(.142f, .931f);
inline constexpr rect cruise = captain_key(.250f, .931f);
inline constexpr rect forward_scope = captain_key(.358f, .931f);
inline constexpr rect thrust{.480f, .929f, .294f, .045f};
inline constexpr rect depth_track{sonar_profile.x + sonar_profile.w + sonar_frame_overhang + .009f,
                                  sonar_profile.y + .032f, .031f, sonar_profile.h - .064f};
inline constexpr rect depth_control{depth_track.x, depth_track.y - .013f, depth_track.w, depth_track.h + .026f};
inline constexpr rect port_mark = captain_key(.786f, .931f);
inline constexpr rect dock = captain_key(.892f, .931f);
inline constexpr rect radio_target = captain_key(.786f, .878f);
glm::vec2 captain_view_scale(float aspect);
glm::vec2 captain_cursor_delta(glm::vec2 mouse_delta, float aspect);
float manual_lift_y(float thrust);
inline constexpr uint32_t course_hold_ticks = 22;
inline constexpr rect take{.58f, .74f, .31f, .17f};
inline constexpr rect return_item{.11f, .74f, .31f, .17f};
inline constexpr rect scope{.08f, .25f, .43f, .53f};
inline constexpr rect turret{.55f, .36f, .37f, .46f};
inline constexpr rect optic_light{.04f, .80f, .25f, .15f};
inline constexpr rect optic_back{.76f, .80f, .20f, .15f};
inline constexpr rect engine_switch{.10f, .68f, .80f, .22f};
inline constexpr std::array modules{
  rect{.34f, .18f, .32f, .24f}, rect{.09f, .49f, .35f, .38f}, rect{.55f, .49f, .36f, .38f}};
inline constexpr std::array status_rows{
  rect{.07f, .27f, .86f, .17f}, rect{.07f, .47f, .86f, .17f}, rect{.07f, .67f, .86f, .17f}};
}

enum class sonar_view { plan, profile };
inline constexpr sonar_view sonar_views[]{sonar_view::plan, sonar_view::profile};
constexpr rect sonar_area(sonar_view view) { return view == sonar_view::plan ? layout::sonar_plan : layout::sonar_profile; }
constexpr rect sonar_opening(sonar_view view) {
  const auto area = sonar_area(view);
  const auto x = layout::sonar_rim;
  const auto y = x * layout::captain_aspect;
  return {area.x + x, area.y + y, area.w - 2 * x, area.h - 2 * y};
}
// Boat-relative offset in metres along the boat's X (forward) and Z (starboard).
glm::dvec2 sonar_plan_offset(glm::dvec3 position, const cabin_motion&);
glm::vec2 sonar_point(sonar_view, glm::dvec3 position, const cabin_motion&, float range);
glm::dvec3 sonar_position(sonar_view, glm::vec2 uv, const cabin_motion&, float range);
// World height difference from the boat for a screen row of the profile view.
double sonar_height_offset(float y, float range);
float sonar_course(glm::vec2 uv, const cabin_motion&, float range);

}
