#include "voyage.h"

#include "cabin_resources.h"
#include "interior_demo.h"

#include <chrono>
#include <cmath>
#include <format>
#include <functional>
#include <iostream>
#include <string_view>
#include <thread>

#include "devils_engine/utils/error.h"
#include "runtime.h"

namespace submarine_coop {
namespace {

// The cabin module installs the post table and the screen scripts once per process.
interior::screen_scripts& scripts() {
  static const auto host = interior::load_cabin(SUBMARINE_CABIN_RESOURCES);
  return *host;
}

using devils_engine::originator::chunk_key;
using devils_engine::utils::error;
constexpr uint64_t seed = 7;
constexpr int64_t delayed_layer = 14; // Water-side boundary at world Z = 240 m.

class ready_collision {
public:
  ready_collision(simulation& boat, const launch_site& start, const bool delay = false)
    : window_{start.position.key, 2, 2}, delay_(delay), boat_(boat), streamer_(factory(), 4) {
    streamer_.set_window(window_);
    wait_for_window();
  }

  void follow_hull() {
    if (window_.centre != boat_.stream_centre()) {
      window_.centre = boat_.stream_centre();
      streamer_.set_window(window_);
      wait_for_window();
    }
  }

  void release_layer() {
    delay_ = false;
    for (auto& deliver : held_) deliver();
    held_.clear();
  }

private:
  chunks::chunk_window window_;
  bool delay_;
  std::vector<std::function<void()>> held_;
  simulation& boat_;
  chunks::chunk_streamer streamer_;

  chunks::generator_factory factory() {
    return [this, base = boat_.factory()] {
      return [this, generate = base()](const chunk_key& key, chunks::chunk_mesh& mesh) {
        generate(key, mesh);
        if (key.z != delayed_layer) return;
        mesh.deliver = [this, deliver = std::move(mesh.deliver)]() mutable {
          if (delay_) {
            held_.push_back(std::move(deliver));
          } else {
            deliver();
          }
        };
      };
    };
  }

  void wait_for_window() {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    chunks::chunk_mesh mesh;
    while (streamer_.stats().present != window_.volume()) {
      if (streamer_.pop_ready(mesh)) continue;
      if (std::chrono::steady_clock::now() > deadline) {
        error{}("seed {}: collision window at ({}, {}, {}) timed out with {}/{} chunks",
                seed, window_.centre.x, window_.centre.y, window_.centre.z, streamer_.stats().present, window_.volume());
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
  }
};

class sailing_fixture {
public:
  sailing_fixture(const jolt_runtime& physics, gn09_next::runtime& world, const launch_site& start, const bool delay = false)
    : boat(physics, world, seed, start, {start.position.key, 2, 2}), collision_(boat, start, delay) {
    boat.tick({});
    if (!boat.stats().launched) error{}("seed {}: unable to launch with the initial collision window", seed);
  }

  void step(const helm& controls) {
    collision_.follow_hull();
    boat.tick(controls);
  }

  void release_layer() { collision_.release_layer(); }
  glm::dvec3 position() const { return chunks::absolute_position(boat.hull().position, chunk_span); }
  float speed() const { return glm::length(boat.hull().linear_velocity); }

  simulation boat;

private:
  ready_collision collision_;
};

void verify_streaming_and_seam(const jolt_runtime& physics, gn09_next::runtime& world, const launch_site& start) {
  sailing_fixture sail(physics, world, start, true);
  for (int i = 0; i < 720; ++i) sail.step({1.0f});
  const auto stopped = sail.position();
  const auto& stats = sail.boat.stats();
  if (stopped.z < 245.0 || stopped.z > 247.0 || sail.speed() > 0.10f ||
      stats.clearance_speed != 0.0f || stats.contact_ticks != 0) {
    error{}("seed {}: with collision delayed past Z=240 m, stopped at {:.2f} m, speed {:.2f}, limit {:.2f}, contacts {}",
            seed, stopped.z, sail.speed(), stats.clearance_speed, stats.contact_ticks);
  }

  sail.release_layer();
  float first_contact_speed = 0.0f;
  float seam_speed = 0.0f;
  for (int i = 0; i < 870; ++i) {
    const auto before = sail.position();
    const float speed = sail.speed();
    const bool first_contact = stats.contact_ticks == 0;
    const auto shifts = stats.origin_shifts;
    sail.step({1.0f});
    if (first_contact && stats.contact_ticks != 0) first_contact_speed = speed;
    if (before.z >= 192.0 && sail.position().z < 192.0 && stats.contact_ticks != 0) seam_speed = sail.speed();
    if (stats.origin_shifts != shifts &&
        (glm::length(sail.position() - before) > 0.12 || std::abs(sail.speed() - speed) > 0.12f)) {
      error{}("seed {}: trajectory jumped at origin shift on tick {}", seed, sail.boat.hull().tick);
    }
  }
  if (sail.position().z >= 184.0 || seam_speed < 3.0f || first_contact_speed < 5.8f ||
      stats.contact_ticks < 15 || stats.unloaded == 0 || stats.origin_shifts == 0) {
    error{}("seed {}: seam run ended at Z={:.2f}, speed at Z=192 {:.2f}, first approach {:.2f}, "
            "contact ticks {}, retired chunks {}, origin shifts {}", seed, sail.position().z, seam_speed,
            first_contact_speed, stats.contact_ticks, stats.unloaded, stats.origin_shifts);
  }
  std::cout << std::format("Seed {}: delayed layer stop at Z={:.2f} m; first contact at {:.2f} m/s; "
                           "slid across Z=192 m at {:.2f} m/s; {} contact ticks, {} chunks retired\n",
                           seed, stopped.z, first_contact_speed, seam_speed, stats.contact_ticks, stats.unloaded);
  std::cout << std::format("Resident {} chunks, {} bodies; worst cooking {:.2f} ms, publication {:.2f} ms\n",
                           stats.resident, stats.static_bodies, stats.worst_cooking_ms, stats.worst_publication_ms);
}

void verify_helm_and_floor(const jolt_runtime& physics, gn09_next::runtime& world, const launch_site& start) {
  sailing_fixture sail(physics, world, start);
  const auto initial = sail.position();
  const auto heading = sail.boat.hull().rotation * glm::vec3(1, 0, 0);
  for (int i = 0; i < 100; ++i) sail.step({-1.0f});
  if (glm::dot(sail.position() - initial, glm::dvec3(heading)) > -2.5) {
    error{}("seed {}: reverse thrust did not back up the hull", seed);
  }
  for (int i = 0; i < 90; ++i) sail.step({.brake = true});
  if (sail.speed() > 0.05f) error{}("seed {}: brake left {:.2f} m/s", seed, sail.speed());

  for (int i = 0; i < 100; ++i) sail.step({.rudder = 1.0f, .vertical_thrust = 1.0f});
  const auto turn = sail.boat.hull().rotation * glm::vec3(1, 0, 0);
  if (glm::cross(heading, turn).y > -0.6f || sail.position().y - initial.y < 2.2) {
    error{}("seed {}: rudder or ascent did not move the hull as commanded", seed);
  }
  for (int i = 0; i < 90; ++i) sail.step({.brake = true});
  const double floor_y = sail.position().y - 40.0 * sail.boat.camera_fraction({0, -40, 0}) - 0.25;
  const auto& stats = sail.boat.stats();
  if (stats.contact_ticks != 0 || floor_y < sail.position().y - 39.0) {
    error{}("seed {}: the vertical impact fixture needs a clear descent to the floor", seed);
  }
  float impact_speed = 0.0f;
  uint64_t impact_tick = 0;
  float slowest_descent = 2.5f;
  for (int i = 0; i < 1000; ++i) {
    const auto before = sail.boat.hull().linear_velocity;
    sail.step({.vertical_thrust = -1.0f});
    const auto tick = sail.boat.hull().tick;
    if (impact_tick == 0 && stats.contact_ticks != 0) {
      impact_tick = tick;
      impact_speed = -before.y;
    }
    if (impact_tick == 0) continue;
    slowest_descent = std::min(slowest_descent, -sail.boat.hull().linear_velocity.y);
    if (tick - impact_tick == 60) break;
  }
  if (impact_speed < 2.45f || slowest_descent > 0.5f || sail.position().y < floor_y) {
    error{}("seed {}: descent contact approach {:.2f} m/s, slowest descent {:.2f} m/s, hull Y {:.2f}, floor Y {:.2f}",
            seed, impact_speed, slowest_descent, sail.position().y, floor_y);
  }
  std::cout << std::format("Seed {}: reverse, brake, turn and ascent passed; floor contact from {:.2f} m/s\n",
                           seed, impact_speed);

  for (int i = 0; i < 110; ++i) sail.step({.vertical_thrust = 1.0f});
  for (int i = 0; i < 60; ++i) sail.step({.brake = true});
  const auto floor = sail.boat.echo({0, -40, 0});
  if (!floor) error{}("seed {}: CRUISE floor contact needs a return from below the hull", seed);
  const auto target = *floor - glm::dvec3(0, 2, 0);
  const auto start_y = sail.position().y;
  const auto contacts_before = stats.contact_ticks;
  interior::ship_state ship;
  const auto& hull = sail.boat.hull();
  interior::cruise_to(ship.helm, target, cabin_sample(hull, hull));
  for (int i = 0; i < 900 && stats.contact_ticks == contacts_before; ++i) {
    sail.step(interior::steer(ship, cabin_sample(hull, hull)));
    interior::arrive(ship.helm, cabin_sample(hull, hull));
  }
  if (stats.contact_ticks == contacts_before || sail.position().y > start_y - .2 ||
      sail.position().y < floor->y || ship.helm.mode != interior::helm_mode::cruising ||
      ship.helm.target_position != target || interior::steer(ship, cabin_sample(hull, hull)).vertical_thrust >= 0)
    error{}("seed {}: CRUISE descent did not reach the floor and keep its target behind the surface", seed);
  std::cout << std::format("Seed {}: CRUISE contacted the floor while still commanding descent to the rock mark\n", seed);
}

void verify_voyage(const jolt_runtime& physics, gn09_next::runtime& world, const launch_site& start) {
  using namespace interior;
  voyage trip(physics, world, scripts(), seed, start, {start.position.key, 2, 2});
  ready_collision collision(trip.boat, start);
  voyage_replay replay;
  const auto& state = trip.room.state();
  const auto& hands = trip.desk.hands();
  const auto& hull = trip.boat.hull();
  const auto& stats = trip.boat.stats();
  const auto forward = hull.rotation * glm::vec3(1, 0, 0);
  const auto initial_pos = state.motion.position;
  const auto step = [&](const actor_input& input = {}) {
    collision.follow_hull();
    trip.tick(input);
  };
  step();
  double distance_at_cut = 0.0;
  float speed_at_cut = 0.0f;
  float peak = 0.0f;
  bool checked_panel_route = false;
  for (int i = 0; i < 820; ++i) {
    if (!checked_panel_route && state.crew.focused == station_id::captain) {
      const auto route = state.motion.position + glm::dvec3(forward * 4.0f);
      const auto range = state.ship.sonar.range();
      step(point_at(hands, layout::console().range_buttons.back().centre()));
      step(point_at(hands, layout::console().sonar_plan.point({.5f, .08f})));
      const auto distant_mark = state.ship.sonar.destination();
      step(point_at(hands, layout::console().auto_switch.centre()));
      step(point_at(hands, layout::console().cruise.centre()));
      if (!distant_mark || glm::distance(*distant_mark, state.motion.position) < 60.0 ||
          state.ship.helm.mode != helm_mode::cruising || state.ship.helm.target_position != *distant_mark ||
          state.command().thrust <= 0)
        error{}("voyage seed {}: CRUISE did not begin driving toward a mark beyond the published window", seed);
      step(point_at(hands, layout::console().range_buttons[1].centre()));
      step(point_at(hands, sonar_point(sonar_view::plan, route, state.motion, range)));
      step(point_at(hands, sonar_point(sonar_view::profile, route, state.motion, range)));
      const auto near_mark = state.ship.sonar.destination();
      if (state.ship.helm.target_position != *distant_mark)
        error{}("voyage seed {}: editing a mark changed the current cruise target", seed);
      step(point_at(hands, layout::console().cruise.centre()));
      if (!near_mark || glm::distance(*near_mark, route) > .03 || state.ship.helm.mode != helm_mode::cruising ||
          state.ship.helm.target_position != *near_mark)
        error{}("voyage seed {}: the panel did not pass the two sonar marks to the live controller", seed);
      for (int i = 0; i < 750 && state.ship.helm.mode == helm_mode::cruising; ++i) step();
      if (state.ship.helm.mode != helm_mode::holding || glm::distance(state.motion.position, *near_mark) >= .19)
        error{}("voyage seed {}: the hull did not reach the sonar mark and resume holding", seed);
      step(point_at(hands, layout::console().auto_switch.centre()));
      checked_panel_route = true;
    }
    const auto aim = replay.next(trip);
    if (aim.primary && replay.cut_tick() == hull.tick) {
      distance_at_cut = glm::distance(state.motion.position, initial_pos);
      speed_at_cut = glm::length(hull.linear_velocity);
    }
    step(aim);
    peak = std::max(peak, state.motion.forward_speed);
    if (replay.cut_tick() > 0 && hull.tick > replay.cut_tick() + 64) break;
  }
  const auto distance = glm::dot(state.motion.position - initial_pos, glm::dvec3(forward));
  const float coast_speed = glm::length(hull.linear_velocity);
  if (!checked_panel_route || replay.cut_tick() == 0 || distance < distance_at_cut + 4.0 ||
      hull.position.key.z >= start.position.key.z ||
      !state.command().powered || !state.command().coast || state.command().brake || peak < 5.75f ||
      coast_speed < speed_at_cut * .70f || coast_speed > speed_at_cut * .80f ||
      !state.crew.grounded || hull.tick != state.tick ||
      state.motion.position != chunks::absolute_position(hull.position, chunk_span)) {
    error{}("voyage seed {}: cut tick {}, travelled {:.2f} m at {:.2f}/{:.2f} m/s, hull/cabin ticks {}/{}",
            seed, replay.cut_tick(), distance, coast_speed, peak, hull.tick, state.tick);
  }
  if (state.crew.focused != station_id::captain)
    step(look_at(state, station_surface(station_id::captain).point(glm::vec2(.5f)), true));
  if (state.crew.focused != station_id::captain) error{}("voyage seed {}: cannot return to the console after coasting", seed);
  step(point_at(hands, layout::console().thrust.point({.997f, .5f})));

  float largest_impulse = 0.0f;
  float cargo_response = 0.0f;
  for (int i = 0; i < 950; ++i) {
    const auto contacts_before = stats.contact_ticks;
    const auto speed_before = hull.linear_velocity;
    const auto cargo_before = state.cargo_velocity;
    step();
    if (stats.contact_ticks == contacts_before) continue;
    const auto actual_delta = glm::conjugate(hull.rotation) * (hull.linear_velocity - speed_before);
    if (glm::distance(actual_delta, state.motion.linear_delta_velocity) > .00001f)
      error{}("voyage seed {}: contact delta differs between worlds at tick {}", seed, hull.tick);
    const float impulse = glm::length(actual_delta);
    if (impulse > largest_impulse) {
      largest_impulse = impulse;
      cargo_response = glm::dot(state.cargo_velocity - cargo_before, -actual_delta / impulse);
    }
    if (largest_impulse > .22f && cargo_response > .08f) break;
  }
  if (largest_impulse <= .22f || cargo_response <= .08f ||
      state.cargo_centre.y < .28f || state.cargo_centre.y > 2.3f) {
    error{}("voyage seed {}: contact impulse {:.3f} m/s, matching cargo response {:.3f} m/s, cargo Y {:.2f}",
            seed, largest_impulse, cargo_response, state.cargo_centre.y);
  }
  std::cout << std::format("Voyage seed {}: travelled {:.2f} m from the cabin, coasted {:.2f} m after HEAVETO, "
                           "rock contact changed hull speed by {:.2f} m/s and pushed cargo {:.2f} m/s\n",
                           seed, distance, distance - distance_at_cut, largest_impulse, cargo_response);
}

void verify_docking(const jolt_runtime& physics, gn09_next::runtime& world) {
  using namespace interior;
  const auto dock = local_outpost(world, seed);
  if (!dock) error{}("docking seed {}: no side dock", seed);
  const auto start = dock_approach(*dock);
  voyage trip(physics, world, scripts(), seed, start, {start.position.key, 2, 2}, dock);
  ready_collision collision(trip.boat, start);
  const auto& room = trip.room.state();
  const auto start_position = chunks::absolute_position(start.position, chunk_span);
  for (int i = 0; i < 100; ++i) trip.tick(walk_to(room, {airlock::x, airlock::seam + 1}));
  if (room.crew.feet.z > 1.60f || room.ship.airlock.hatch_opening != 0 || trip.boat.walker())
    error{}("docking seed {}: the sealed shutter let the player through at Z {:.2f}", seed, room.crew.feet.z);
  for (int i = 0; i < 80; ++i) trip.tick(walk_to(room, {-4, 0}));

  docking_replay replay;
  std::optional<glm::dvec3> latched_position;
  bool saw_capture = false, saw_outpost = false, saw_return = false;
  float capture_nudge = 0;
  for (uint32_t i = 0; i < 2000 && !replay.complete(); ++i) {
    collision.follow_hull();
    const bool outside = trip.boat.walker().has_value();
    const auto feet_before = outside ? chunks::absolute_position(trip.boat.walker()->feet, chunk_span) : trip.to_world(room.crew.feet);
    trip.tick(replay.next(trip));
    const bool now_outside = trip.boat.walker().has_value();
    if (now_outside != outside) {
      const auto feet_after = now_outside ? chunks::absolute_position(trip.boat.walker()->feet, chunk_span) : trip.to_world(room.crew.feet);
      if (glm::distance(feet_before, feet_after) > .08 || std::abs(trip.to_cabin(feet_after).y) > .12 || room.crew.aboard == now_outside)
        error{}("docking seed {}: discontinuous or duplicated actor at the seam, moved {:.3f} m", seed,
                glm::distance(feet_before, feet_after));
      saw_outpost |= now_outside;
      saw_return |= !now_outside;
    }
    saw_capture |= trip.boat.capturing();
    capture_nudge = std::max(capture_nudge, glm::length(room.motion.linear_delta_velocity));
    if (room.ship.airlock.docking->status == dock_status::berthed) {
      const auto position = chunks::absolute_position(trip.boat.hull().position, chunk_span);
      if (!latched_position) latched_position = position;
      if (*latched_position != position)
        error{}("docking seed {}: a latched hull moved while the airlock was in use", seed);
    }
  }
  if (!latched_position || !replay.complete() || replay.walk_distance() < 2.0 || !saw_capture || !saw_outpost || !saw_return ||
      capture_nudge < .35f || glm::distance(*latched_position, start_position) < .75 ||
      trip.boat.walker() || room.ship.airlock.docking->status != dock_status::berthed || room.ship.airlock.hatch_opening != 1) {
    const auto feet = trip.boat.walker() ? trip.to_cabin(chunks::absolute_position(trip.boat.walker()->feet, chunk_span)) : room.crew.feet;
    error{}("docking seed {}: incomplete round trip, dock state {}, capture {}, out {}, back {}, actor ({:.2f}, {:.2f}, {:.2f}), "
            "walked {:.2f} m, nudge {:.2f} m/s", seed, int(room.ship.airlock.docking->status), saw_capture, saw_outpost, saw_return,
            feet.x, feet.y, feet.z, replay.walk_distance(), capture_nudge);
  }
  std::cout << std::format("Docking seed {} sector ({}, {}): walked {:.2f} m in GN09 and back through the fixed hatch\n",
                           seed, dock->sector.x, dock->sector.y, replay.walk_distance());
}

void verify_turning_frame() {
  hull_state before;
  before.position = {{12, -4, 16}, {0, 0, 16.0}};
  before.rotation = glm::angleAxis(1.0f, glm::vec3(0, 1, 0));
  before.linear_velocity = {2, 0, 0};
  auto after = before;
  chunks::rebase(after.position, chunk_span);
  after.angular_velocity = {0, .25f, 0};
  after.tick = 1;
  const auto sample = cabin_sample(before, after);
  const auto arm = glm::vec3(2, 0, 0);
  const auto at_bow = sample.frame_delta(sample.hull_centre + arm, glm::vec3(0));
  if (sample.linear_delta_velocity != glm::vec3(0) || sample.yaw_rate != -.25f ||
      glm::distance(at_bow, glm::vec3(-.125f * tick_seconds, 0, -.50f)) > .00001f ||
      sample.position != chunks::absolute_position(before.position, chunk_span))
    error{}("voyage: frame rebase or angular acceleration produced the wrong cabin delta");
}

}
}

int main(const int argc, char** argv) {
  try {
    using namespace submarine_coop;
    scripts();
    gn09_next::runtime world;
    const jolt_runtime physics;
    if (argc == 2 && std::string_view(argv[1]) == "--docking") {
      verify_docking(physics, world);
      return 0;
    }
    const auto start = starting_site(world, seed);
    verify_streaming_and_seam(physics, world, start);
    verify_helm_and_floor(physics, world, start);
    verify_turning_frame();
    verify_voyage(physics, world, start);
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
