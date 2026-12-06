#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <glm/vec2.hpp>

#include "interior.h"

namespace submarine_coop::interior {

// One tick of a player's hands on the focused screen. The cursor is in fractions of the canvas.
struct screen_event {
  glm::vec2 cursor{.5f};
  bool primary = false; // Pressed this tick.
  bool primary_held = false;
  bool secondary = false; // The repair button pressed this tick.
  float dt = 0; // Seconds.
};

// Where a screen script draws: rectangles in fractions of the window, colours as 0xRRGGBB.
class screen_painter {
public:
  enum class align : uint8_t { left, centre, right };
  virtual ~screen_painter() = default;
  virtual glm::vec2 size() const = 0;
  virtual void fill(float x, float y, float w, float h, uint32_t rgb, float radius) = 0;
  virtual void line(float x1, float y1, float x2, float y2, uint32_t rgb, float weight) = 0;
  virtual void disc(float x, float y, float radius_px, uint32_t rgb) = 0;
  virtual void text(float x, float y, float w, float h, std::string_view value, int size_px, uint32_t rgb, align where,
                    float padding_px) = 0;
};

struct screen_source {
  station_id post = station_id::none;
  std::string name; // Chunk name for diagnostics.
  std::string text;
};

// The Lua screens of the cabin in one sandboxed state per process. A post script defines
//   draw(ui, view, operator)          -- every visible frame; operator is nil for passers-by
//   input(event, view, operator, cmd) -- each tick of the local player focused on the post
// view is a fresh copy of the boat's state, so a script cannot change C++ data through it. operator is the
// player's table at this post: it is created on focus and dropped on leaving. cmd:send(name, ...) checks the
// closed vocabulary, the post and the budget; it returns true or false and the reason.
// A Lua error or an exhausted instruction budget is a critical error of the script.
class screen_scripts {
public:
  screen_scripts(const screen_settings&, const screen_source& kit, std::span<const screen_source> screens);
  ~screen_scripts();
  screen_scripts(const screen_scripts&) = delete;
  screen_scripts& operator=(const screen_scripts&) = delete;

  bool has(station_id) const noexcept;
  // Follows the local player's focus: the operator table of a post exists while that post is focused.
  void observe(station_id focused);
  void input(station_id, const screen_event&, const cabin_state&, std::vector<command>& out);
  void draw(station_id, screen_painter&, const cabin_state&);
  // cmd:send refusals since construction: unknown verbs, wrong posts, bad arguments, budget.
  uint64_t refusals() const noexcept;

private:
  struct impl;
  std::unique_ptr<impl> impl_;
};

}
