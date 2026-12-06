#pragma once

#include <vector>

#include "interior.h"
#include "captain_screen.h"
#include "screen_scripts.h"

namespace submarine_coop::interior {

// One player's hands on the focused screen. This state never leaves the player's client.
struct operator_state {
  glm::vec2 cursor{.5f};
  captain_operator captain;
};

// Turns one player's pointer into commands for the post in focus. A post with a screen script gets the pointer
// as a screen event and its script sends the commands; the console still knows the layout of the other posts.
// It reads the last published state; the simulation receives only commands.
class console {
public:
  explicit console(screen_scripts& screens) : screens_(&screens) {}
  // Call before the cabin step with the state that step starts from.
  void handle(const actor_input&, const cabin_state&, std::vector<command>& out);
  // Call after the cabin step. A new focus or optic view starts with a centred cursor and no gesture.
  void observe(const cabin_state&);
  const operator_state& hands() const noexcept { return hands_; }

private:
  screen_scripts* screens_;
  operator_state hands_;
  station_id focused_ = station_id::none;
  bool remote_ = false;
};

}
