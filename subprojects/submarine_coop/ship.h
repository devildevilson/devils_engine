#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

#include "helm.h"

namespace submarine_coop::interior {

enum class station_id : uint8_t { none, captain, breaker, status, rail, radio, locker, optics, engineering, airlock };

// Fixed-tick motion in the cabin frame and navigation pose in world metres. Axes and heading follow frame.h:
// the heading grows towards starboard and yaw_rate is its rate.
struct cabin_motion {
  float forward_speed = 0;
  glm::vec3 linear_delta_velocity{0};
  glm::dvec3 position{0};
  float vertical_speed = 0;
  float heading = 0;
  float yaw_rate = 0;
  glm::vec3 angular_velocity{0};
  glm::vec3 angular_delta_velocity{0};
  glm::vec3 hull_centre{0};
  bool preview_contacts = true; // The placeholder radio contacts (preview_contacts()); the game turns them off.

  glm::vec3 frame_delta(glm::vec3 point, glm::vec3 relative_velocity) const;
};

struct navigation_mark {
  glm::dvec3 position{0};
  std::string name;
};

// Placeholder radio contacts until the world has signal sources: the screens check draws and selects them, the game
// runs without (cabin_motion::preview_contacts = false), so its radio shows NO SIGNAL.
struct preview_contact {
  std::string_view name;
  glm::dvec3 position;
};
std::span<const preview_contact> preview_contacts();

inline constexpr std::array<float, 3> sonar_ranges{30, 60, 120};

enum class helm_mode : uint8_t { manual, holding, cruising };

// Setpoints of the captain's console. The autopilot turns them into a helm command.
struct helm_system {
  float thrust = 0;
  float vertical = 0;
  float course = 0;
  helm_mode mode = helm_mode::manual;
  glm::dvec3 target_position{0};

  bool automatic() const { return mode != helm_mode::manual; }
};

// The boat's power: the plant (the PHY05 reactor, `E` on it in the engine room) feeds everything that runs on power —
// the engines, the bilge pump and the optics with their lights; the engine switch (the engineering post) cuts the
// engines alone. The cabinet feeds of PHY05 are not wired yet (the author's decision of 2026-12-09).
struct power_system {
  bool reactor = true;
  bool engines = true;

  bool driving() const { return reactor && engines; }
};

struct sonar_system {
  bool active = true;
  size_t scale = 1;
  std::optional<navigation_mark> mark;
  std::optional<double> target_y;

  float range() const { return sonar_ranges[scale]; }
  std::optional<glm::dvec3> destination() const;
};

struct radio_system {
  size_t selected = 0;
  std::optional<navigation_mark> mark;
};

enum class fault : uint8_t { arcing, burnt, burning, fixed };

struct breaker_box {
  std::array<fault, 3> condition{fault::arcing, fault::burnt, fault::burning};
};

// What the status terminal shows. Passers-by see the same page as the operator.
struct status_display {
  int module = -1;
  bool faults_only = false;
};

struct locker_system {
  size_t slot = 0;
  std::array<uint8_t, 2> stock{3, 4};
};

// The motors turn each optic towards its target at a bounded rate.
inline constexpr float optic_turn_per_tick = .008f;
inline const glm::vec2 optic_aim_limit{.95f, .50f};
struct optics_system {
  bool periscope = true; // The device selected on the optics post.
  std::array<bool, 2> light{};
  std::array<glm::vec2, 2> aim{glm::vec2(0), glm::vec2(0)};
  std::array<glm::vec2, 2> aim_target{glm::vec2(0), glm::vec2(0)};

  size_t device() const { return periscope ? 0 : 1; }
};

enum class dock_status : uint8_t { far, align, slow_down, ready, capturing, berthed };

struct dock_panel {
  double distance = 0;
  dock_status status = dock_status::far;
};

// The dock lock: `latched` while the dock collar holds the boat at an outpost (the voyage sets it at the end of the
// capture and clears it on release); the dock lock's outer hatch opens only then. `hatch_opening` is 1 while that
// hatch is open (the sign over the inner hatch lights). `docking` is the captain's dock readout near an outpost.
struct airlock_system {
  float hatch_opening = 0;
  bool latched = false;
  std::optional<dock_panel> docking;
};

// Boat equipment. It belongs to the boat rather than to a player and keeps working with nobody aboard. Each system is
// a component of the boat's entity (components.h); ship_state is the copy the cabin publishes for screens and panels.
struct ship_state {
  helm_system helm;
  power_system power;
  sonar_system sonar;
  radio_system radio;
  breaker_box breaker;
  status_display status;
  locker_system locker;
  optics_system optics;
  airlock_system airlock;
};

enum class work_kind : uint8_t { none, repair, extinguish };
inline constexpr uint32_t repair_ticks = 72;
inline constexpr uint32_t extinguish_ticks = 38;

struct crew_work {
  work_kind kind = work_kind::none;
  int module = -1;
  uint32_t age = 0;
};

// One crew member as the simulation publishes them. The cursor and unfinished gestures stay with the console.
struct crew_state {
  glm::vec3 feet{0};
  float heading = 0;
  float pitch = 0;
  bool grounded = false;
  glm::vec3 eye{0};
  glm::vec3 view_direction{1, 0, 0};
  station_id aimed_at = station_id::none;
  station_id focused = station_id::none;
  bool remote = false; // Looking through an optic from the focused post.
  bool aboard = true;
  crew_work work;
  std::array<uint8_t, 2> pockets{};
  std::optional<uint8_t> suit; // A number among the boat's suits; none without a suit.
};

// The closed vocabulary of the boat's posts. Setpoints carry the value to set, so repeats are harmless.
// Switches carry the wanted position (flag), never "flip": a repeated or delayed command cannot undo itself.
enum class verb : uint8_t {
  heave_to, set_auto, set_thrust, set_vertical, set_depth, set_course, cruise,
  set_sonar, sonar_scale, mark_plan, mark_depth, take_radio_mark,
  set_engines,
  repair, extinguish,
  set_status_filter, status_select,
  radio_select, radio_send,
  locker_select, locker_take, locker_put,
  optics_open, set_optics_light, optics_aim, optics_close,
  dock_port, set_berth,
  wear_suit, take_off_suit,
};
inline constexpr verb last_verb = verb::take_off_suit;
// The locker holds at most this many kinds of suits (the boat set's `suits`).
inline constexpr uint32_t max_suits = 4;

struct command {
  station_id station = station_id::none;
  verb what = verb::heave_to;
  int32_t index = 0;
  glm::dvec3 value{0};
};

// Names of the closed vocabularies as scripts and configuration spell them.
std::string_view station_name(station_id);
std::optional<station_id> station_by_name(std::string_view);

// What a verb carries. index: a list position below count; number: a finite value, |value| <= limit when limit > 0;
// point: finite coordinates (count of them); flag: a switch position, index 0 (off) or 1 (on), a boolean in Lua.
enum class verb_argument : uint8_t { none, index, number, point, flag };
struct verb_schema {
  std::string_view name;
  verb_argument argument = verb_argument::none;
  uint32_t count = 0;
  float limit = 0;
};
const verb_schema& schema_of(verb);
std::optional<verb> verb_by_name(std::string_view);
// Whether a post offers the verb.
bool allowed(station_id, verb);

// outside: valid, but carried out by the owner of the hull, for example the docking clamp.
enum class command_result : uint8_t { applied, refused, outside };

// The boat's equipment as the rules see it: references to the systems, wherever they live (the components of the boat's
// entity, or a published ship_state).
struct ship_view {
  helm_system& helm;
  power_system& power;
  sonar_system& sonar;
  radio_system& radio;
  breaker_box& breaker;
  status_display& status;
  locker_system& locker;
  optics_system& optics;
  airlock_system& airlock;
};

// What the rules of the posts change in a crew member.
struct crew_view {
  station_id& focused;
  bool& remote;
  crew_work& work;
  std::array<uint8_t, 2>& pockets;
  // The worn suit, a number among the `suits` kinds the boat's locker holds.
  std::optional<uint8_t>& suit;
  uint32_t suits = 0;
};

// The caller has already checked that the crew member stands at the focused post and can reach it.
command_result apply(ship_view, crew_view, const command&, const cabin_motion&);
// Equipment that moves on its own each tick.
void advance(ship_view);
// Work of a crew member at the breaker box.
void advance_work(ship_view, crew_view);
void cancel_work(crew_work&);

// Helm actions that also have system triggers, such as a power cut or the docking clamp.
void heave_to(helm_system&, const cabin_motion&);
// The plant on or off. Off, the engines stop (the helm heaves to), the optics' lights go out; the crew member's optic
// view closes in the cabin.
void switch_reactor(ship_view, bool on, const cabin_motion&);
// engage: hold the current position; release: manual. Engaging an automatic helm changes nothing.
void set_auto(helm_system&, const cabin_motion&, bool engage);
void cruise_to(helm_system&, glm::dvec3 destination, const cabin_motion&);

// The autopilot.
float ordered_course(const helm_system&, const cabin_motion&);
helm steer(const helm_system&, const power_system&, const cabin_motion&);
void arrive(helm_system&, const cabin_motion&);

}
