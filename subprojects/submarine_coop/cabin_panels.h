#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include <glm/vec2.hpp>

#include "devils_engine/demiurg/resource_system.h"
#include "devils_engine/visage/world_panels.h"
#include "console.h"
#include "screen_types.h"

namespace submarine_coop::interior {

// Fonts of the post panels, faces 0..3 of the batch: Crimson, B612, DSEG14 and Share Tech Mono. Scripts choose them by
// the font resource (request(id)); the host names each face by the handle of its font.
inline constexpr size_t cabin_face_count = 4;
inline constexpr std::array<std::string_view, cabin_face_count> cabin_face_ids{
  "fonts/crimson.roman", "fonts/B612/B612-Regular", "fonts/dseg14-classic/dseg14-classic-latin-400-normal",
  "fonts/Share_Tech_Mono/ShareTechMono-Regular"};
// Four faces of one fixed-advance font without an atlas, for panels drawn without a screen (tests, servers).
std::array<devils_engine::visage::world_ui_face, cabin_face_count> headless_faces();

// Pixels of a post panel on its surface: height reference pixels high with the surface's aspect.
inline constexpr float panel_height = 240;
glm::vec2 panel_size(const surface&, float height = panel_height);
// The batch of the panels and native screens: pixel sizes of the canvas (radii, weights, font sizes, paddings) are
// given for a window panel_height pixels high and scale with the actual window.
inline constexpr devils_engine::visage::world_ui_options panel_options{
  .max_font_px = 128, .default_font_px = 24, .reference_height = panel_height};
// The panel height of a post on its surface: the captain's console draws at three times the reference pixels, close
// to the full-screen console in the 1200x740 window (font sizes round to whole pixels, and at 240 px its small
// labels would round coarsely).
float post_panel_height(station_id);

// The Lua panels of the cabin's posts, a devils_engine::visage::world_panels module. Scripts take resources from the
// cabin module and the fonts' registry (request, require); the style module screens/style runs once in the panels'
// shared environment. A post script defines one immediate-mode function
//   draw(view, operator, cmd)
// called every frame the panel is drawn. view is a fresh copy of the boat's state, so a script cannot change C++
// data through it. operator and cmd exist only for the local player focused on the post (nil for passers-by):
// operator is the player's table at this post, created on focus and dropped on leaving; cmd:send(name, ...) checks
// the closed vocabulary, the post and the budget of one draw, and returns true or false and the reason.
// A Lua error or an exhausted instruction budget is a critical error of the script.
//
// Besides nk, panel and the resources the panels see `cabin`: cabin.layout() (the captain's console from layouts/captain.tavl with
// the sonar areas and openings), the sonar geometry of the boat being drawn (sonar_point, sonar_position,
// sonar_course, sonar_height_offset, plan_offset), manual_lift_y, degrees (compass degrees of a heading) and
// sonar_image (the texture of a sonar picture, nil while the renderer has none).
class cabin_panels {
public:
  // face_names: the font of each face, from one registry (scripts request fonts from it).
  cabin_panels(std::span<const devils_engine::visage::world_ui_face> faces,
               std::span<const devils_engine::demiurg::resource_handle> face_names, devils_engine::visage::world_ui_options,
               const cabin_sources&);
  ~cabin_panels();
  cabin_panels(const cabin_panels&) = delete;
  cabin_panels& operator=(const cabin_panels&) = delete;

  devils_engine::visage::world_panels& panels() noexcept;
  bool has(station_id) const noexcept;
  std::vector<station_id> scripted() const;

  // Begins a frame. focused is the post of the local operator (none when nobody is at a post): its operator table
  // lives while the focus stays. pointer is the operator's pointer in pixels of the focused panel.
  void begin(station_id focused, const std::optional<devils_engine::visage::world_ui_pointer>& pointer);
  // Draws one post panel. The focused one (one per frame, at any place in it) appends its commands to out.
  bool draw(station_id post, glm::vec2 size_px, const devils_engine::visage::world_ui_transform&, const cabin_state&, bool focused,
            std::vector<command>& out);
  // cmd:send refusals since construction: unknown verbs, wrong posts, bad arguments, budget.
  uint64_t refusals() const noexcept;
  // The renderer has the boat's sonar pictures this frame: cabin.sonar_image gives their textures.
  void set_sonar_ready(bool) noexcept;

private:
  struct impl;
  std::unique_ptr<impl> impl_;
};

// The operator's panel without a screen, as a client's renderer draws it every frame: the pointer the console latched
// goes to the focused post and its commands back to the console. Frames are drawn until the panel has seen the hands
// of this tick: a press over a button the last frame saw down (up, then down), a press released in the same tick
// (down, then up). Without a scripted focus it only ends the operator table of the last focus.
void draw_operator_frame(cabin_panels&, console&, const cabin_state&);

}
