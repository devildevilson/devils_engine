#pragma once

#include <optional>
#include <vector>

#include "interior.h"

namespace submarine_coop::interior {

// One player's hands on the focused screen. This state never leaves the player's client.
struct operator_state {
  glm::vec2 cursor{.5f};
};

// The pointer a Lua panel of the focused post gets in the next frame: the cursor in fractions of the panel, a button
// is down while held or when it was pressed since the last frame, so a press shorter than a frame still reaches it.
struct panel_hands {
  station_id post = station_id::none;
  glm::vec2 cursor{.5f};
  bool left = false;
  bool right = false;
};

// Turns one player's pointer into commands for the post in focus. It reads the last published state; the
// simulation receives only commands. The console knows the layout of the native posts; a post with a Lua panel
// sends its commands from the panel's draw in a frame: the console lends that frame the pointer (take_pointer) and
// keeps what the panel sent (submit) for the next tick (take_panel_commands).
class console {
public:
  explicit console(std::vector<station_id> scripted) : scripted_(std::move(scripted)) {}
  // Call before the cabin step with the state that step starts from.
  void handle(const actor_input&, const cabin_state&, std::vector<command>& out);
  // Call after handle: appends what the focused panel sent since the last tick.
  void take_panel_commands(std::vector<command>& out);
  // Call after the cabin step. A new focus or optic view starts with a centred cursor and no gesture.
  void observe(const cabin_state&);
  const operator_state& hands() const noexcept { return hands_; }

  // For a frame of the panels: the pointer of the focused Lua panel, nothing without one. Ends the press latch.
  // A press that comes while the last frame still saw the button down first gives a frame with it up. Frames come
  // after ticks, and the cursor can move in a later tick: a press is shown where it was pressed and a release where
  // it was released, as the ticks saw them.
  std::optional<panel_hands> take_pointer();
  // A press waits for the next frame (see take_pointer).
  bool press_pending() const noexcept { return pressed_; }
  // The panel has not seen the hands as they are now: a press waits, or it still sees a released button down.
  bool frame_pending() const noexcept { return pressed_ || (shown_down_ && !held_); }
  // The commands the focused panel sent in a frame; a panel that is not the focus any more sends nothing.
  void submit(station_id post, const std::vector<command>& commands);
  bool scripted(station_id) const noexcept;

private:
  std::vector<station_id> scripted_;
  operator_state hands_;
  std::vector<command> pending_;
  station_id focused_ = station_id::none;
  bool remote_ = false;
  bool held_ = false;
  bool pressed_ = false;
  bool secondary_ = false;
  bool shown_down_ = false; // What the last frame saw of the primary button.
  glm::vec2 press_at_{0};
  std::optional<glm::vec2> release_at_;
};

}
