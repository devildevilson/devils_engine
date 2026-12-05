#include "sonar.h"

#include <algorithm>
#include <cmath>
#include <numbers>

#include <glm/geometric.hpp>

namespace submarine_coop::interior {
namespace {
constexpr uint64_t ping_interval = 132;
constexpr float full_turn = 2 * std::numbers::pi_v<float>;
constexpr float angular_step = full_turn / 72;

float quantize(const float value, const float step) { return std::round(value / step) * step; }
}

void sonar_history::step(const cabin_state& state, const trace& reflect, const std::optional<glm::dvec3> beacon) {
  const auto& nav = state.ship.sonar;
  const float range = nav.range();
  const auto& last = last_ping();
  const auto age = state.tick - last.tick;
  const bool idle = last.range == 0 || age > sweep_ticks;
  ping_requested_ = nav.active && (ping_requested_ || !was_active_ || scale_ != nav.scale);
  if (nav.active && idle && (ping_requested_ || age >= ping_interval)) {
    auto& ping = pings_[next_];
    next_ = (next_ + 1) % pings_.size();
    ping.tick = state.tick;
    ping.range = range;
    ping.pose = state.motion;
    ping_requested_ = false;
    const glm::vec3 forward{std::cos(state.motion.heading), 0, std::sin(state.motion.heading)};
    for (const auto view : sonar_views) {
      auto& echoes = ping.echoes[size_t(view)];
      echoes.clear();
      if (state.motion.preview_contacts) {
        for (const auto& contact : preview_contacts()) {
          if (glm::distance(contact.position, state.motion.position) <= range)
            echoes.push_back(contact.position);
        }
      } else if (reflect) {
        constexpr int beams = 96;
        for (int i = 0; i < beams; ++i) {
          const float angle = full_turn * i / beams;
          const auto ray = view == sonar_view::plan ? glm::vec3(std::cos(angle), 0, std::sin(angle))
            : std::cos(angle) * forward + glm::vec3(0, std::sin(angle), 0);
          if (const auto point = reflect(range * ray)) echoes.push_back(*point);
        }
      }
    }
  }
  if (!nav.active && (was_active_ || state.tick >= listen_tick_)) {
    listen_tick_ = state.tick + 20;
    listen_pose_ = state.motion;
    signal_ = state.motion.preview_contacts ? std::optional(preview_contacts()[1].position) : beacon;
    if (signal_ && glm::distance(*signal_, state.motion.position) > range) signal_.reset();
  }
  was_active_ = nav.active;
  scale_ = nav.scale;
}

float sonar_history::wave_radius(const cabin_state& state) const {
  const auto& ping = last_ping();
  const auto age = state.tick - ping.tick;
  if (ping.range == 0 || age > sweep_ticks) return -1;
  return (float(age) / sweep_ticks) * ping.range / state.ship.sonar.range();
}

void sonar_history::visible(const cabin_state& state, const sonar_view view, std::vector<sonar_return>& out) const {
  out.clear();
  const auto area = sonar_area(view);
  const float range = state.ship.sonar.range();
  for (const auto& ping : pings_) {
    if (ping.range == 0) continue;
    const float age = float(state.tick - ping.tick);
    if (age > persistence_ticks + sweep_ticks) continue;
    auto correction = ping.pose;
    const auto drift = state.motion.position - ping.pose.position;
    correction.position += glm::dvec3(quantize(float(drift.x), 2), quantize(float(drift.y), 2), quantize(float(drift.z), 2));
    correction.heading += quantize(std::remainder(state.motion.heading - ping.pose.heading, full_turn), angular_step);
    for (const auto& echo : ping.echoes[size_t(view)]) {
      const float delay = sweep_ticks * float(glm::distance(echo, ping.pose.position)) / ping.range;
      if (age < delay || age >= delay + persistence_ticks) continue;
      const auto uv = area.local(sonar_point(view, echo, correction, range));
      const float fade = 1 - (age - delay) / persistence_ticks;
      out.push_back({uv, fade * fade, false});
    }
  }
  if (state.ship.sonar.active || !signal_) return;
  const auto origin = sonar_point(view, listen_pose_.position, listen_pose_, range);
  const auto direction = area.local(sonar_point(view, *signal_, listen_pose_, range)) - area.local(origin);
  if (glm::length(direction) < .001f) return;
  const float bearing = quantize(std::atan2(direction.y, direction.x), full_turn / 36);
  // Plot a bearing on a fixed arc. A listening contact does not provide range.
  for (const float spread : {-.07f, 0.0f, .07f}) {
    const auto uv = area.local(origin) + .24f * glm::vec2(std::cos(bearing + spread), std::sin(bearing + spread));
    out.push_back({uv, .82f, true});
  }
}

}
