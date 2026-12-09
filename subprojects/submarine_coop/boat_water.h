#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "boat_design.h"
#include "boat_hull.h"

// Water in the boat (slice P3 of the PHY05 port, docs/SUBMARINE_COOP_SHIP.md): compartment levels, leaks of the plating
// and their jets, the head and flow of open doors and damaged apertures, the pump, the dive lock's fill and drain, and the
// water pressure on a crew member. The PHY05 laws are copied as they are; the sea outside is the world's: its surface in
// the set's frame comes from the boat's depth in GN09 each tick. Everything is in the set's frame (+Z forward, +Y up).
// The state that lasts between ticks lives in the components below; leaks, heads, flows and jets are recomputed from it.
namespace submarine_coop::boat {

inline constexpr float water_density = 1000.0f;

// A jet through an opening: mouth, direction of the flow, speed and flow. A crack gives spray: seen, not pushing. The
// momentum flux ρ·Q·v is kept along the jet, which widens as a cone, so a body takes the share of the flux it covers.
// `length` is the free path to the first obstacle; in the air (`ballistic`) the jet falls.
struct jet {
  Vec3 mouth, axis;
  float speed, radius, flow;
  bool spray = false;
  float length = 0;
  bool ballistic = false;
  float floor = -1e9f; // The floor a falling jet spreads over.
  float age = 0;       // Seconds since the source appeared or last grew.
  // The path of a drowned jet under the room's water and the length over which the water damps it by e.
  float wet = 0;
  float fade = 0;

  float momentum(float along = 0) const;
  float width(float along) const;
  Vec3 centre(float along) const;
};

// A leak: a connected group of holes (or cracks) between one pair of sides, one jet and one flow. A crack's area is a
// slit along the cell.
struct hull_leak {
  std::vector<tile> cells;
  region inner, outer;
  bool crack;
  float area, low, high;
  Vec3 centre, normal;
  float flow = 0; // Positive into `inner`.
};

// A body in a jet: the share of the jet's section it covers and the distance from the mouth where it meets the jet first.
struct jet_contact {
  float share, along;
};
// A body as a segment a–b of this radius in a jet; spray touches nothing.
std::optional<jet_contact> contact(const jet&, Vec3 a, Vec3 b, float radius);
// The pull towards the mouth from the side the water leaves: direction and speed of the flow at the point.
std::optional<std::pair<Vec3, float>> suction(const jet&, Vec3 point, float pad);
// The mean speed of the water in the cone's section: the momentum flux ρ·π·b²·u² is kept.
float mean_speed(const jet&, float along);
Vec3 closest_on_segment(Vec3 a, Vec3 b, Vec3 point);

// Components of the boat's entity.
struct compartment_water {
  std::vector<float> volume; // m³ in each compartment.
};

// What the next tick needs to know a source again: the age of each source's surge by its key (door, leak, aperture) and
// the key of the leak each holed or cracked cell belonged to, so a welded edge or a split does not make a leak new.
struct water_source {
  uint64_t key = 0;
  float area = 0;
  float age = 0;
};
struct leak_cell {
  uint32_t cell = 0;
  uint32_t key = 0;
  bool crack = false;
};
struct water_memory {
  std::vector<water_source> sources; // Sorted by key.
  std::vector<leak_cell> cells;      // Sorted by cell.
};

// The pump switch and the dive lock's request to fill. Slice P5 joins them with the boat's equipment (ship.h).
struct water_controls {
  bool pump = true;
  bool fill = false;
};

// Component of a crew member: the worn suit (a number among the set's suits) and the time under pressure past its limit.
// Past half a second the crew member is out of action: no walking, no work, until the run starts again (PHY05).
struct crew_pressure {
  std::optional<uint8_t> suit;
  float exposure = 0;
  bool disabled = false;
};

struct water_view {
  compartment_water& water;
  water_memory& memory;
  water_controls& controls;
};

// The pressure past which a crew member in this suit (or without one) is out of action, Pa.
float pressure_limit(const boat_layout&, const crew_pressure&);

class water_model {
public:
  explicit water_model(const boat_layout&);

  // Sizes the components for the set: the compartments start dry.
  void start(const water_view&) const;
  // One tick. `sea_level` is the sea's surface in the set's frame, `pump_fed` whether the pump has power. Jets from below
  // tear laid deck sheets through `hull`; the result says whether the structure changed.
  bool advance(const hull_view&, const water_view&, hull_bodies& hull, float sea_level, bool pump_fed);

  // The room a point is in; outside the compartments it is the sea.
  region where(Vec3 point) const;
  // A dry space outside the hull joined to a compartment, or none: the dock collar while the boat is latched belongs to
  // the dock lock's chamber (its air, its water), not to the sea.
  void join(std::optional<bounds> space, region room);
  // Water over the floor of a compartment, m.
  float level(region) const;
  float head(region) const;
  // Excess water pressure at a height of a room or the sea, Pa: ρ·g·(head − y) under water.
  float pressure(region, float y) const;
  bool submerged(Vec3 point) const;
  // The water's surface over a point: the sea's, or the room's (its floor when dry).
  float surface_at(Vec3 point) const;
  // The share of a compartment's volume under water.
  float fullness(region) const;
  // The depth over the floor the dive lock fills to: up to the sea, not above the ceiling.
  float fill_goal(region chamber) const;
  // The flow through an open door, m³/s, positive towards `a`.
  float door_flow(passage) const;
  float sea_level() const noexcept { return sea_; }
  // The direction into side `a` through a passage, along its normal.
  Vec3 into_a(const doorway&) const;
  // What opens the lock doors this tick.
  lock_conditions lock(const water_controls&, bool docked) const;
  std::span<const jet> jets() const noexcept { return jets_; }
  std::span<const hull_leak> leaks() const noexcept { return leaks_; }

  // The change of a loose body's velocity this tick from the jets and the water: a jet speeds it up towards the water's
  // speed by its share of the momentum flux, the mouth pulls, the water brakes; a small item floats, a crate sinks.
  Vec3 push(Vec3 point, Vec3 velocity, float pad, float mass, bool sinks, Vec3 gravity) const;

private:
  struct orifice_flow {
    float flow = 0, speed = 0, middle = 0, wet = 0;
  };

  void collect_leaks(const hull_view&);
  void compute_heads(const hull_view&, const water_view&);
  orifice_flow orifice(region inner, region outer, float area, float low, float high) const;
  float equalize(const compartment_water&, region from, region to) const;
  float full(size_t room) const;
  float surface_of(region) const;
  void trace(jet&, const hull_bodies&) const;
  bool tear_sheets(const hull_view&, hull_bodies&) const;

  const boat_layout& layout_;
  float sea_ = 0;
  std::vector<float> levels_;
  std::vector<float> fullness_;
  std::optional<bounds> pocket_;
  region pocket_room_ = region::outside;
  std::vector<float> goals_;
  std::vector<float> heads_;
  std::vector<uint8_t> filled_;
  std::vector<float> door_flows_;
  std::vector<float> patch_flows_;
  std::vector<hull_leak> leaks_;
  std::vector<jet> jets_;
  // The plating the leaks were collected from: they are collected again when it changes.
  std::vector<uint8_t> leak_plating_;
  bool leaks_known_ = false;
};

}
