#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include <glm/gtc/quaternion.hpp>

#include "devils_engine/playground/chunk_streaming.h"

#include "helm.h"
#include "fixture.h"
#include "frame.h"
#include "devils_engine/kinesis/runtime.h"

namespace gn09_next { class runtime; }

namespace submarine_coop {

namespace chunks = devils_engine::gn03;

inline constexpr float max_speed = 6.0f;
inline constexpr double chunk_span = 16.0;
inline constexpr double berth_range = 1.8;
inline constexpr float berth_yaw_range = .45f;

struct hull_state {
  chunks::local_frame position;
  glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
  glm::vec3 linear_velocity{0.0f};
  glm::vec3 angular_velocity{0.0f};
  uint64_t tick = 0;
};

struct launch_site {
  chunks::local_frame position;
  float heading = 0.0f; // See frame.h.
};

struct physics_stats {
  bool launched = false;
  float clearance_speed = 0.0f; // Speed the currently ready collision allows.
  size_t resident = 0;
  size_t static_bodies = 0;
  size_t unloaded = 0;
  uint64_t contact_ticks = 0;
  uint64_t origin_shifts = 0;
  double worst_cooking_ms = 0.0;
  double worst_publication_ms = 0.0;
};

// A blow of the hull against the rock in a tick, in the hull's axes from its centre: a ram (a new contact pressing into
// the rock fast) or a scrape (a slide along it, once every few metres). `direction` goes into the rock for a ram and
// along the slide for a scrape; `speed` is the speed into the rock or along it.
enum class impact_kind : uint8_t { ram, scrape };
struct hull_impact {
  impact_kind kind = impact_kind::ram;
  glm::vec3 point{0};
  glm::vec3 direction{0};
  float speed = 0;
};

struct outpost_walker {
  chunks::local_frame feet;
  float heading = 0;
  float pitch = 0;
  glm::vec3 velocity{0};
};

launch_site starting_site(gn09_next::runtime& world, uint64_t seed);

class simulation {
public:
  // hull_form: the boat's rough outer form around the hull's centre in the hull's axes (convex hull of the points).
  simulation(const devils_engine::kinesis::runtime&, gn09_next::runtime& world, uint64_t seed, const launch_site& start,
             chunks::chunk_window window, std::span<const glm::vec3> hull_form);
  ~simulation();

  // The streamer and all delivered chunks must retire before this simulation. Cooking runs on
  // the streamer's workers, with delivery on the same thread that owns tick().
  chunks::generator_factory factory();
  void tick(const helm& controls);
  // The chunks whose collision the last tick published, in order. Live, a tick publishes what was delivered since the
  // last one; delivery follows the streamer's workers and the frames, so a replay names the chunks of each tick instead:
  // script_publication before the tick, once delivered() says they all have arrived.
  const std::vector<devils_engine::originator::chunk_key>& published() const;
  // The blows of the last tick against the rock.
  const std::vector<hull_impact>& impacts() const;
  void script_publication(std::span<const devils_engine::originator::chunk_key>);
  bool delivered(std::span<const devils_engine::originator::chunk_key>) const;
  devils_engine::originator::chunk_key window_centre() const;
  const hull_state& hull() const;
  const physics_stats& stats() const;
  const std::vector<std::array<glm::vec3, 3>>& hull_triangles() const;
  bool can_berth(const launch_site&) const;
  bool capturing() const;
  bool berthed() const;
  bool begin_berth(const launch_site&);
  bool release_berth();
  void install_berth_fixtures(std::span<const fixture>, glm::vec3 cabin_origin);
  bool enter_outpost(const outpost_walker&);
  void leave_outpost();
  void walk_outpost(float forward, float right, float turn_delta, float pitch_delta);
  const std::optional<outpost_walker>& walker() const;
  // The chunk the collision window should centre on: the hull's, or the walker's in the outpost.
  devils_engine::originator::chunk_key stream_centre() const;
  // Moves the collision window to stream_centre(), retires the bodies outside it and returns the centre. Call it once
  // per frame, after the ticks, and give the streamer the same centre: the streamer keeps a chunk present while it
  // stays inside its own window and never delivers it again, so a window that moved on a tick between frames (and
  // came back) would leave a hole in the collision.
  devils_engine::originator::chunk_key move_window();
  // Fraction of the chase-camera motion from the hull towards a desired offset in world axes.
  float camera_fraction(const glm::vec3& offset) const;
  std::optional<glm::dvec3> echo(const glm::vec3& offset) const;

private:
  struct implementation;
  std::unique_ptr<implementation> impl_;
};

}
