#include "console.h"

#include <algorithm>
#include <array>

namespace submarine_coop::interior {
namespace {

void send(std::vector<command>& out, const station_id at, const verb what, const int32_t index = 0,
          const glm::dvec3 value = glm::dvec3(0)) {
  out.push_back({at, what, index, value});
}

template <size_t N>
int hit(const std::array<rect, N>& areas, const glm::vec2 point) {
  for (size_t i = 0; i < N; ++i) {
    if (areas[i].contains(point)) return int(i);
  }
  return -1;
}

}

void console::handle(const actor_input& input, const cabin_state& state, std::vector<command>& out) {
  const auto& crew = state.crew;
  const auto at = crew.focused;
  if (at == station_id::none || input.leave) return;
  auto& cursor = hands_.cursor;
  const bool optic_aim = crew.remote && input.aim_held;
  if (optic_aim) {
    const auto& optics = state.ship.optics;
    const auto target = glm::clamp(optics.aim_target[optics.device()] + glm::vec2(input.turn_delta, input.pitch_delta),
                                   -optic_aim_limit, optic_aim_limit);
    send(out, at, verb::optics_aim, 0, glm::dvec3(target.x, target.y, 0));
  } else {
    cursor = glm::clamp(cursor + input.cursor_delta, glm::vec2(.007f), glm::vec2(.993f));
  }
  if (crew.remote) {
    if (input.optic_back) {
      send(out, at, verb::optics_close);
    } else if (input.primary && !optic_aim) {
      if (layout::optic_light.contains(cursor))
        send(out, at, verb::set_optics_light, state.ship.optics.light[state.ship.optics.device()] ? 0 : 1);
      if (layout::optic_back.contains(cursor)) send(out, at, verb::optics_close);
    }
    return;
  }
  if (scripted(at)) {
    // The panel sees the press in its next frame, at the cursor of this tick. A press without a hold is released in
    // the same tick.
    if (input.primary && !pressed_) press_at_ = cursor;
    if (!input.primary_held && (held_ || input.primary) && !release_at_) release_at_ = cursor;
    held_ = input.primary_held;
    pressed_ = pressed_ || input.primary;
    secondary_ = secondary_ || input.repair;
    return;
  }
  switch (at) {
    case station_id::breaker:
      if (input.repair || input.primary) {
        if (const int module = hit(layout::modules, cursor); module >= 0)
          send(out, at, input.repair ? verb::repair : verb::extinguish, module);
      }
      break;
    case station_id::optics:
      if (!input.primary) break;
      if (layout::scope.contains(cursor)) send(out, at, verb::optics_open, 0);
      else if (layout::turret.contains(cursor)) send(out, at, verb::optics_open, 1);
      break;
    default: break;
  }
}

void console::take_panel_commands(std::vector<command>& out) {
  out.insert(out.end(), pending_.begin(), pending_.end());
  pending_.clear();
}

void console::observe(const cabin_state& state) {
  if (state.crew.focused == focused_ && state.crew.remote == remote_) return;
  focused_ = state.crew.focused;
  remote_ = state.crew.remote;
  hands_ = {};
  pending_.clear();
  held_ = pressed_ = secondary_ = shown_down_ = false;
  release_at_.reset();
}

std::optional<panel_hands> console::take_pointer() {
  if (remote_ || !scripted(focused_)) return std::nullopt;
  if (pressed_ && shown_down_) {
    shown_down_ = false;
    const auto at = release_at_.value_or(hands_.cursor);
    release_at_.reset();
    return panel_hands{focused_, at, false, false};
  }
  if (pressed_) {
    const panel_hands result{focused_, press_at_, true, secondary_};
    pressed_ = secondary_ = false;
    shown_down_ = true;
    return result;
  }
  const auto at = !held_ && shown_down_ && release_at_ ? *release_at_ : hands_.cursor;
  const panel_hands result{focused_, at, held_, secondary_};
  if (!held_) release_at_.reset();
  secondary_ = false;
  shown_down_ = held_;
  return result;
}

void console::submit(const station_id post, const std::vector<command>& commands) {
  if (post != focused_ || remote_) return;
  pending_.insert(pending_.end(), commands.begin(), commands.end());
}

bool console::scripted(const station_id post) const noexcept {
  return post != station_id::none && std::ranges::find(scripted_, post) != scripted_.end();
}

}
