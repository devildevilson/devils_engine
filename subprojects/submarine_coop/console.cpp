#include "console.h"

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
      if (layout::optic_light.contains(cursor)) send(out, at, verb::optics_light);
      if (layout::optic_back.contains(cursor)) send(out, at, verb::optics_close);
    }
    return;
  }
  const screen_event event{.cursor = cursor, .primary = input.primary, .primary_held = input.primary_held,
                           .secondary = input.repair, .dt = float(tick_seconds)};
  if (screens_->has(at)) {
    screens_->input(at, event, state, out);
    return;
  }
  switch (at) {
    case station_id::captain: captain_input(event, state, hands_.captain, out); break;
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

void console::observe(const cabin_state& state) {
  screens_->observe(state.crew.focused);
  if (state.crew.focused == focused_ && state.crew.remote == remote_) return;
  focused_ = state.crew.focused;
  remote_ = state.crew.remote;
  hands_ = {};
}

}
