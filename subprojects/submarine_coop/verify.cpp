// The hull in GN09 without the cabin: chunk streaming with a collision layer held back and released, the slide across
// a chunk seam with origin shifts, and the cabin's frame delta on a turning, rebased hull; the session's ECS world as a
// snapshot; the boat's dock lock mated to an outpost's side dock. Scenarios of the helm, the voyage and docking are left
// to the replays (panel, dock, optics): new content changes them on every step.

#include "voyage.h"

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
  return 0;
}
