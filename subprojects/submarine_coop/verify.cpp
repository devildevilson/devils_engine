// The hull in GN09 without the cabin: chunk streaming with a collision layer held back and released, the slide across
// a chunk seam with origin shifts, and the cabin's frame delta on a turning, rebased hull; the session's ECS world as a
// snapshot; the boat's dock lock mated to an outpost's side dock. Scenarios of the helm, the voyage and docking are left
// to the replays (panel, dock, optics): new content changes them on every step.

#include "session_tape.h"

#include <chrono>
#include <array>
#include <vector>
#include <numbers>
#include <filesystem>
#include <cmath>
#include <format>
#include <functional>
#include <iostream>
#include <thread>

#include "devils_engine/aesthetics/serialization.h"
#include "devils_engine/utils/error.h"
#include "cabin_resources.h"
#include "components.h"
#include "runtime.h"

namespace submarine_coop {
namespace {

using devils_engine::originator::chunk_key;
using devils_engine::utils::error;
constexpr uint64_t seed = 7;
constexpr int64_t delayed_layer = 14; // Water-side boundary at world Z = 240 m.
// The checks of the hull in the world keep the 10 m test hull they were measured with (octagonal rings scaled to these
// half sizes): the world's contracts do not follow the boat set, whose outer form the game sails.
const glm::vec3 test_hull_half{5.0f, 1.45f, 1.85f};
// The cabin origin of the old 10 m cabin under that hull, for the frame delta check.
const glm::vec3 test_cabin_origin{0, -1.30f, 0};

std::vector<glm::vec3> test_hull() {
  struct ring {
    float along;
    float scale;
  };
  constexpr std::array rings{ring{-1.0f, 0.38f}, ring{-0.58f, 1.0f}, ring{0.58f, 1.0f}, ring{1.0f, 0.38f}};
  std::vector<glm::vec3> points;
  for (const auto [along, scale] : rings) {
    for (int side = 0; side < 8; ++side) {
      const float angle = float(side) * std::numbers::pi_v<float> / 4;
      points.emplace_back(along * test_hull_half.x, std::sin(angle) * scale * test_hull_half.y,
                          std::cos(angle) * scale * test_hull_half.z);
    }
  }
  return points;
}

class ready_collision {
public:
  ready_collision(simulation& boat, const launch_site& start, const bool delay = false)
    : window_{start.position.key, 2, 2}, delay_(delay), boat_(boat), streamer_(factory(), 4) {
    streamer_.set_window(window_);
    wait_for_window();
  }

  void follow_hull() {
    if (const auto centre = boat_.move_window(); window_.centre != centre) {
      window_.centre = centre;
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
  sailing_fixture(const devils_engine::kinesis::runtime& physics, gn09_next::runtime& world, const launch_site& start, const bool delay = false)
    : boat(physics, world, seed, start, {start.position.key, 2, 2}, test_hull()), collision_(boat, start, delay) {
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

void verify_streaming_and_seam(const devils_engine::kinesis::runtime& physics, gn09_next::runtime& world, const launch_site& start) {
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
  // The blows: the first contact at full speed is a ram into the rock ahead; the slide along the seam scrapes.
  size_t rams = 0, scrapes = 0;
  float first_ram = 0;
  for (int i = 0; i < 870; ++i) {
    const auto before = sail.position();
    const float speed = sail.speed();
    const bool first_contact = stats.contact_ticks == 0;
    const auto shifts = stats.origin_shifts;
    sail.step({1.0f});
    if (first_contact && stats.contact_ticks != 0) first_contact_speed = speed;
    for (const auto& blow : sail.boat.impacts()) {
      if (glm::length(blow.point) > glm::length(test_hull_half) + .05f || std::abs(glm::length(blow.direction) - 1) > 1e-3f)
        error{}("seed {}: a blow at ({:.2f}, {:.2f}, {:.2f}) off the hull or with a direction of length {:.3f}", seed,
                blow.point.x, blow.point.y, blow.point.z, glm::length(blow.direction));
      if (blow.kind == impact_kind::ram) {
        if (first_contact && first_ram == 0) first_ram = blow.speed;
        if (blow.speed < 1.5f) error{}("seed {}: a ram at {:.2f} m/s", seed, blow.speed);
        ++rams;
      } else {
        if (blow.speed < 1.0f) error{}("seed {}: a scrape at {:.2f} m/s", seed, blow.speed);
        ++scrapes;
      }
    }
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
  if (first_ram == 0 || scrapes == 0)
    error{}("seed {}: the first contact's ram {:.2f} m/s, {} rams and {} scrapes over the run", seed, first_ram, rams, scrapes);
  std::cout << std::format("Seed {}: the first contact rams at {:.2f} m/s; {} rams and {} scrapes over the run\n", seed,
                           first_ram, rams, scrapes);
  std::cout << std::format("Seed {}: delayed layer stop at Z={:.2f} m; first contact at {:.2f} m/s; "
                           "slid across Z=192 m at {:.2f} m/s; {} contact ticks, {} chunks retired\n",
                           seed, stopped.z, first_contact_speed, seam_speed, stats.contact_ticks, stats.unloaded);
  std::cout << std::format("Resident {} chunks, {} bodies; worst cooking {:.2f} ms, publication {:.2f} ms\n",
                           stats.resident, stats.static_bodies, stats.worst_cooking_ms, stats.worst_publication_ms);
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
  const auto sample = cabin_sample(before, after, test_cabin_origin);
  const auto arm = glm::vec3(2, 0, 0);
  const auto at_bow = sample.frame_delta(sample.hull_centre + arm, glm::vec3(0));
  if (sample.linear_delta_velocity != glm::vec3(0) || sample.yaw_rate != -.25f ||
      glm::distance(at_bow, glm::vec3(-.125f * tick_seconds, 0, -.50f)) > .00001f ||
      sample.position != chunks::absolute_position(before.position, chunk_span))
    error{}("voyage: frame rebase or angular acceleration produced the wrong cabin delta");
}

}
}

namespace submarine_coop {
namespace {

// The components of the session's world make a snapshot: dump, stage and dump again give the same bytes, and the staged
// components (the coastal set's structure among them) are what the cabin published. Restoring the physics from it is not checked here.
void verify_cabin_snapshot(const devils_engine::kinesis::runtime& physics) {
  using namespace interior;
  namespace serial = devils_engine::aesthetics::serial;
  const auto set = boat::load_boat(std::filesystem::path(SUBMARINE_BOATS) / "coastal/coastal_boat.tavl");
  load_cabin(SUBMARINE_CABIN_RESOURCES, set);
  devils_engine::aesthetics::world ecs;
  const auto boat = ecs.gen_entityid();
  cabin_motion motion;
  motion.heading = .4f;
  motion.position = {10, -40, 5};
  cabin room(physics, ecs, boat, set, motion, .32f);
  room.mark_port({12.5, -41, 7.25});
  room.show_dock({2.5, dock_status::align});
  for (int i = 0; i < 40; ++i) {
    room.step({.forward = 1, .turn_delta = .02f}, {}, motion);
  }

  const auto bytes = serial::dump_world(&ecs);
  serial::reader input(bytes);
  auto staged = serial::stage_world(input);
  if (!staged) error{}("cabin snapshot: the session's world of {} bytes does not load back", bytes.size());
  if (serial::dump_world(&*staged) != bytes) error{}("cabin snapshot: the loaded world dumps other bytes");

  const auto& state = room.state();
  const auto* clock = staged->get<cabin_clock>(boat);
  const auto* sonar = staged->get<sonar_system>(boat);
  const auto* airlock = staged->get<airlock_system>(boat);
  const auto* body = staged->get<crew_body>(room.crew());
  const auto* moving = staged->get<crew_motion>(room.crew());
  const auto* load = staged->get<cargo_body>(room.cargo());
  const auto* plating = staged->get<hull_plating>(boat);
  const auto* openings = staged->get<boat_openings>(boat);
  const auto* stance = staged->get<crew_stance>(room.crew());
  const auto structure = room.structure();
  if (plating == nullptr || openings == nullptr || stance == nullptr || plating->cells != structure.plating.cells ||
      openings->open != structure.openings.open || stance->mode != state.figure.mode ||
      stance->swim != state.figure.swimming || stance->low != state.crouched || stance->force != state.figure.force)
    error{}("cabin snapshot: the boat's plating, doors or the crew member's stance differ after loading");
  // The water: the levels the cabin published come from the staged volumes, and the sources and leaks it remembers.
  const auto* water = staged->get<compartment_water>(boat);
  const auto* memory = staged->get<water_memory>(boat);
  const auto* pressure = staged->get<crew_pressure>(room.crew());
  if (water == nullptr || memory == nullptr || staged->get<water_controls>(boat) == nullptr || pressure == nullptr ||
      water->volume.size() != state.water.levels.size() || memory->sources.empty() || pressure->suit != state.crew.suit)
    error{}("cabin snapshot: the boat's water or the crew member's suit is missing or differs after loading");
  for (size_t i = 0; i < water->volume.size(); ++i) {
    const auto& room_set = structure.layout.compartments[i];
    if (room_set.depth_at(water->volume[i]) != state.water.levels[i])
      error{}("cabin snapshot: '{}' holds water for {} m after loading, the cabin published {} m", room_set.id,
              room_set.depth_at(water->volume[i]), state.water.levels[i]);
  }
  if (clock == nullptr || sonar == nullptr || airlock == nullptr || body == nullptr || moving == nullptr || load == nullptr)
    error{}("cabin snapshot: a component of the boat, the crew member or the cargo is missing after loading");
  if (clock->tick != state.tick || !sonar->mark || sonar->mark->name != "PORT" ||
      sonar->mark->position != state.ship.sonar.mark->position || airlock->hatch_opening != state.ship.airlock.hatch_opening ||
      !airlock->docking || airlock->docking->status != dock_status::align || body->feet != state.crew.feet ||
      body->heading != state.crew.heading || moving->locomotion == glm::vec3(0) ||
      load->centre != state.cargo_centre || load->rotation != state.cargo_rotation)
    error{}("cabin snapshot: the loaded components differ from the cabin's published state at tick {}", state.tick);
}

// The boat's dock lock mated to the first side dock: the collar's seam lies on the outpost's hatch and the hatch looks into
// the outpost. Read independently of local_outpost: the same station is found again by its hatch.
void verify_dock_mate(gn09_next::runtime& world) {
  const auto set = boat::load_boat(std::filesystem::path(SUBMARINE_BOATS) / "coastal/coastal_boat.tavl");
  const auto hatch = interior::dock_hatch_of(set);
  if (!hatch) error{}("dock mate: the coastal set has no dock lock");
  const auto dock = local_outpost(world, seed, *hatch, cabin_origin_of(set));
  if (!dock) error{}("dock mate: seed {} has no side dock in the local sectors", seed);
  const auto rotation = heading_rotation(dock->mate.heading);
  const auto seam = chunks::absolute_position(dock->mate.position, chunk_span) +
                    glm::dvec3(rotation * (hatch->seam() + cabin_origin_of(set)));
  const auto outward = rotation * hatch->outward;
  for (int x = -1; x <= 1; ++x) {
    for (int z = -1; z <= 1; ++z) {
      const auto station = world.chain().get("outpost", seed, gn09_next::key(x, z));
      const auto& meta = station->field("station_meta", "hatch");
      const glm::dvec3 point{meta.get(0, 0), meta.get(0, 1), meta.get(0, 2)};
      if (std::hypot(point.x - seam.x, point.z - seam.z) > 1e-3) continue;
      const double c = station->field("station_meta", "yaw_c").get(0), s = station->field("station_meta", "yaw_s").get(0);
      if (glm::distance(glm::dvec3(outward), glm::dvec3(-s, 0, c)) > 1e-4)
        error{}("dock mate: the boat's dock hatch looks along ({:.3f}, {:.3f}), the outpost's hatch along ({:.3f}, {:.3f})",
                outward.x, outward.z, -s, c);
      std::cout << std::format("Dock mate: the collar's seam lies on the outpost's hatch at ({:.2f}, {:.2f}, {:.2f}), heading "
                               "{:.3f}\n", seam.x, seam.y, seam.z, dock->mate.heading);
      return;
    }
  }
  error{}("dock mate: no outpost hatch at the collar's seam ({:.2f}, {:.2f}, {:.2f})", seam.x, seam.y, seam.z);
}

// The session's tape (session_tape.h): a voyage sails with the chunks published as the streamer's workers deliver them,
// with the captain's thrust from the console, and is recorded; a new voyage replays the tape with the deliveries taken
// in another rhythm and matches the recorded state on every tick. A tape cut inside a tick plays the ticks before it.
void verify_session_replay(const devils_engine::kinesis::runtime& physics, gn09_next::runtime& world) {
  using namespace interior;
  const auto boat_set = std::filesystem::path(SUBMARINE_BOATS) / "coastal/coastal_boat.tavl";
  const auto set = boat::load_boat(boat_set);
  const auto cabin_module = load_cabin(SUBMARINE_CABIN_RESOURCES, set);
  const auto start = starting_site(world, seed);
  const chunks::chunk_window window{start.position.key, 2, 2};
  const auto path = std::filesystem::temp_directory_path() / "submarine_coop_world_verify.tape";
  constexpr uint64_t sailing_ticks = 900;

  // The crew member stands before the captain's post, looking at it, before the first tick of both voyages.
  const auto stand_at_helm = [](voyage& trip) {
    const auto& face = station_surface(station_id::captain);
    const auto centre = face.point(glm::vec2(.5f));
    const auto& crew = trip.room.state().crew;
    const float eye_height = crew.eye.y - crew.feet.y;
    const auto feet = glm::vec3(centre.x, 0, centre.z) + glm::normalize(glm::vec3(face.normal().x, 0, face.normal().z)) * .55f;
    const auto look = centre - (feet + glm::vec3(0, eye_height, 0));
    trip.room.leave_actor();
    trip.room.board_actor({feet, glm::vec3(0), heading_of(look), std::atan2(look.y, glm::length(glm::vec2(look.x, look.z)))});
  };

  uint64_t recorded = 0, moves = 0, publishing_ticks = 0, launched_at = 0, blows = 0;
  double hash_ms = 0;
  {
    voyage trip(physics, world, set, cabin_module, seed, start, window);
    stand_at_helm(trip);
    session_recorder recorder(path, {seed, boat_name(boat_set), false, start, int32_t(window.horizontal_radius),
                                     int32_t(window.vertical_radius), 0, session_content(boat_set)});
    chunks::chunk_streamer streamer(trip.boat.factory(), 4);
    streamer.set_window(window);
    chunks::chunk_mesh mesh;
    uint64_t sailed = 0;
    while (sailed < sailing_ticks) {
      if (recorded > 20000) error{}("session replay: the boat did not launch in {} ticks", recorded);
      while (streamer.pop_ready(mesh)) {}
      actor_input input;
      input.use = recorded == 1;
      if (recorded == 3) {
        if (trip.room.state().crew.focused != station_id::captain)
          error{}("session replay: the crew member set before the captain's post did not focus it");
        trip.desk.submit(station_id::captain, {command{station_id::captain, verb::set_thrust, 0, {1, 0, 0}}});
      }
      trip.tick(input);
      const auto began = std::chrono::steady_clock::now();
      recorder.tick(trip, input, 0);
      hash_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
      ++recorded;
      if (!trip.boat.published().empty()) ++publishing_ticks;
      blows += trip.boat.impacts().size();
      if (trip.boat.stats().launched && launched_at == 0) launched_at = recorded;
      if (trip.boat.stats().launched) ++sailed;
      const auto before = trip.boat.window_centre();
      if (const auto centre = trip.boat.move_window(); centre != before) {
        recorder.window_moved();
        streamer.set_window({centre, window.horizontal_radius, window.vertical_radius});
        ++moves;
      }
      // A frame's worth of wall time between ticks: the workers deliver while the boat sails.
      std::this_thread::sleep_for(std::chrono::microseconds(500));
    }
  }
  if (moves == 0 || publishing_ticks < 3 || blows == 0)
    error{}("session replay: the recording moved the window {} times, published on {} ticks and struck the rock {} times; "
            "the replay would not wait or stamp", moves, publishing_ticks, blows);

  const session_tape tape(path);
  if (tape.ticks().size() != recorded || tape.truncated())
    error{}("session replay: the tape holds {} of {} ticks", tape.ticks().size(), recorded);
  {
    voyage trip(physics, world, set, cabin_module, seed, tape.header().start, window);
    stand_at_helm(trip);
    session_replay replay(tape);
    chunks::chunk_streamer streamer(trip.boat.factory(), 2);
    streamer.set_window(window);
    chunks::chunk_mesh mesh;
    // The deliveries come in another rhythm: at most one chunk between ticks.
    for (uint64_t loop = 0;; ++loop) {
      if (loop > 2'000'000) error{}("session replay: stuck at tick {}", replay.played());
      streamer.pop_ready(mesh);
      const auto step = replay.step(trip);
      if (step == replay_step::finished) break;
      if (step == replay_step::waiting) std::this_thread::sleep_for(std::chrono::microseconds(200));
      if (step == replay_step::window_moved)
        streamer.set_window({trip.boat.window_centre(), window.horizontal_radius, window.vertical_radius});
    }
    if (replay.divergence())
      error{}("session replay: the replayed state differs from the recording at tick {} of {}", *replay.divergence(), recorded);
    if (replay.played() != recorded || replay.hashes_compared() != recorded)
      error{}("session replay: {} ticks played and {} hashes compared of {}", replay.played(), replay.hashes_compared(), recorded);
  }

  // A recording process that stopped while writing leaves the last tick cut short.
  std::filesystem::resize_file(path, std::filesystem::file_size(path) - 5);
  const session_tape cut(path);
  if (!cut.truncated() || cut.ticks().size() != recorded - 1)
    error{}("session replay: a tape cut inside its last tick reads {} ticks{}", cut.ticks().size(),
            cut.truncated() ? "" : " and is not marked cut");
  std::filesystem::remove(path);
  std::cout << std::format("Session replay: {} ticks recorded (launch at {}, {} ticks publishing chunks, {} window moves, "
                           "{} blows against the rock), replayed with other deliveries, every tick's hash matched; recording a tick {:.3f} ms\n",
                           recorded, launched_at, publishing_ticks, moves, blows, hash_ms / double(recorded));
}

}
}

int main() {
  using namespace submarine_coop;
  gn09_next::runtime world;
  const devils_engine::kinesis::runtime physics;
  const auto start = starting_site(world, seed);
  verify_streaming_and_seam(physics, world, start);
  verify_turning_frame();
  verify_cabin_snapshot(physics);
  verify_dock_mate(world);
  verify_session_replay(physics, world);
  return 0;
}
