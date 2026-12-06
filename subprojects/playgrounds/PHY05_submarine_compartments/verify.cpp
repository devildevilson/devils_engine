#include "lab.h"

#include <cmath>
#include <iostream>

#include "devils_engine/utils/error.h"

namespace devils_engine::phy05 {
namespace {

constexpr std::array<std::string_view, 4> torn_tiles{
  "stern_leak.0.0", "stern_leak.1.0", "stern_leak.0.1", "stern_leak.1.1"
};

void require(const bool condition, const std::string_view message) {
  if (!condition) utils::error{}("PHY05 verification: {}", message);
}

void advance(lab& simulation, const int ticks, const Vec3 motion = Vec3::sZero(), const bool low = false) {
  for (int i = 0; i < ticks; ++i) {
    simulation.step({motion, low});
  }
}

void walk_to(lab& simulation, const int dimension, const float value, const bool low = false) {
  const auto direction = value < simulation.feet()[dimension] ? -1.0f : 1.0f;
  Vec3 motion = Vec3::sZero();
  motion.SetComponent(uint32_t(dimension), direction);
  for (int i = 0; i < 1000; ++i) {
    if ((value - simulation.feet()[dimension]) * direction <= .04f) return;
    simulation.step({motion, low});
  }
  utils::error{}("PHY05 verification: route to coordinate {} on axis {} stopped at ({}, {}, {})",
    value, dimension, simulation.feet().GetX(), simulation.feet().GetY(), simulation.feet().GetZ());
}

bool use(lab& simulation, const passage which) {
  return simulation.operated({target_kind::door, uint8_t(which)}, action::use);
}

bool operate(lab& simulation, const device which, const action operation = action::use) {
  return simulation.operated({target_kind::device, uint8_t(which)}, operation);
}

bool visible(const lab& simulation, const target item, const Vec3 point) {
  const auto selected = simulation.aim(simulation.eye(), (point - simulation.eye()).Normalized());
  return selected && selected->kind == item.kind && selected->index == item.index;
}

void geometry(const boat_layout& design) {
  require(std::abs(design.shell_radius(0) - design.radius) < .01f && design.shell_radius(21.9f) < .02f,
          "capsule did not taper to its ends");
  require(std::abs(design.beam_at(-5.4f, 3.1f) - std::sqrt(design.radius * design.radius - 3.1f * 3.1f)) < .01f,
          "lounge did not share the rounded upper port quadrant");

  lab layout(design);
  walk_to(layout, 2, 10);
  require(visible(layout, {target_kind::door, uint8_t(design.passage_index("bridge"))}, {1.45f, 1.53f, 10}),
          "could not select the bridge door from the corridor");
  walk_to(layout, 0, 2.60f);
  require(layout.location() == design.region_index("bridge"), "starboard route did not reach the bridge");
  walk_to(layout, 0, -2.8f);
  require(layout.location() == design.region_index("weapons"), "port route did not reach the opposite control room");
  walk_to(layout, 0, -.62f);
  walk_to(layout, 2, 16);
  require(layout.location() == design.region_index("cargo"), "the forward corridor did not terminate at the stores");
  walk_to(layout, 2, 3.65f);
  require(use(layout, design.passage_index("forward_bulkhead")), "forward corridor bulkhead could not close");
  advance(layout, 50, -Vec3::sAxisZ());
  require(layout.feet().GetZ() > 3, "closed corridor bulkhead let the actor through");
  require(use(layout, design.passage_index("forward_bulkhead")), "forward corridor bulkhead could not reopen");

  walk_to(layout, 2, -5.12f);
  walk_to(layout, 0, -3.1f);
  require(layout.location() == design.region_index("port_lounge") && !layout.crouched(), "ordinary lounge doorway blocked standing");
  advance(layout, 110, -Vec3::sAxisX());
  require(layout.feet().GetX() < -4.50f && layout.feet().GetX() > -design.radius &&
    std::abs(layout.feet().GetY()) < .10f, "the curved pressure hull did not contain the player on the port side");

  lab engine(design);
  walk_to(engine, 2, -10.45f);
  walk_to(engine, 0, 0);
  advance(engine, 61, -Vec3::sAxisZ());
  require(engine.feet().GetZ() > -12.0f, "closed engine hatch leaked collision");
  require(use(engine, design.passage_index("engine")), "engine hatch failed to open");
  advance(engine, 50, -Vec3::sAxisZ());
  require(engine.feet().GetZ() > -11.90f, "standing character crossed low engine hatch");
  walk_to(engine, 2, -12.02f, true);
  require(!use(engine, design.passage_index("engine")), "hatch closed on the actor");
  advance(engine, 1);
  require(engine.crouched(), "actor stood up below the low hatch");
  walk_to(engine, 2, -14.4f, true);
  advance(engine, 4);
  require(!engine.crouched() && engine.location() == design.region_index("engine"), "crouching character could not reach engine");
  walk_to(engine, 0, -3.95f);
  require(visible(engine, {target_kind::hull, uint8_t(design.patch_index("engine"))}, engine.hull_marker(design.patch_index("engine")).centre),
          "aim could not reach the engine hull panel from inside");
}

void flood_and_power(const boat_layout& design) {
  lab simulation(design);
  const target panel{target_kind::hull, uint8_t(design.patch_index("engine"))};
  for (uint8_t stage = 1; stage <= last_damage_stage; ++stage) {
    require(simulation.operated(panel, action::damage) && simulation.damage(design.patch_index("engine")) == stage,
            "damage skipped a stage");
  }
  require(!simulation.operated(panel, action::damage), "damage overflowed");
  advance(simulation, 1400);
  require(simulation.level(design.region_index("aft")) == 0 && simulation.level(design.region_index("engine")) > .55f,
          "closed engine hatch failed to isolate flooding");
  require(operate(simulation, device::local, action::damage) && simulation.optic_ready(), "pump fault also killed optics");
  require(use(simulation, design.passage_index("aft_bulkhead")) && use(simulation, design.passage_index("engine")), "could not isolate aft corridor");
  advance(simulation, 350);
  require(simulation.level(design.region_index("aft")) > .09f && simulation.level(design.region_index("main")) == 0,
          "water did not stay within the engine and sealed aft section");
  require(use(simulation, design.passage_index("engine")), "empty engine hatch refused to close");
  const float aft_level = simulation.level(design.region_index("aft"));

  require(operate(simulation, device::relay, action::damage) && !simulation.optic_ready(),
          "forward feed fault failed to stop optics");
  require(operate(simulation, device::local, action::repair), "pump branch refused repair");
  advance(simulation, 180);
  require(simulation.level(design.region_index("aft")) < aft_level, "pump stayed off after local repair");
  require(operate(simulation, device::relay, action::repair) && simulation.optic_ready(), "forward feed repair failed");
  simulation.set_optic_heading(1.0f);
  advance(simulation, 10);
  require(simulation.optic_heading() > .05f && simulation.optic_heading() < .20f, "optical head jumped to commanded angle");
  require(operate(simulation, device::head, action::damage) && !simulation.optic_ready(), "external optic fault was ignored");
  require(operate(simulation, device::head, action::repair) && simulation.optic_ready(), "head refused repair");
  for (uint8_t stage = last_damage_stage; stage > 0; --stage) {
    require(simulation.operated(panel, action::repair) && simulation.damage(design.patch_index("engine")) == stage - 1,
            "repair skipped a stage");
  }
  const float engine_level = simulation.level(design.region_index("engine"));
  advance(simulation, 60);
  require(simulation.level(design.region_index("engine")) == engine_level, "repaired panel continued leaking");
  require(!simulation.operated(panel, action::repair), "repair underflowed");
}

void lock_cycles(const boat_layout& design) {
  lab dock(design);
  require(!use(dock, design.passage_index("dock_outer")), "outer dock hatch opened before capture");
  require(operate(dock, device::dock), "dock would not latch");
  walk_to(dock, 2, -.35f);
  require(use(dock, design.passage_index("dock_inner")) && !use(dock, design.passage_index("dock_outer")), "dock hatch interlock failed");
  walk_to(dock, 0, -3.2f);
  require(use(dock, design.passage_index("dock_inner")) && use(dock, design.passage_index("dock_outer")), "dry lock transition failed");
  require(!operate(dock, device::dock), "dock released with outer hatch open");
  walk_to(dock, 0, -9.5f);
  require(dock.location() == design.region_index("station") && !dock.crouched(), "standing route did not reach workshop");
  const target workshop{target_kind::hull, uint8_t(design.patch_index("station"))};
  require(dock.operated(workshop, action::damage), "workshop hull block did not accept damage");
  advance(dock, 120);
  require(dock.level(design.region_index("station")) > 0 && dock.level(design.region_index("main")) == 0, "workshop leak reached central corridor");

  lab blocked(design);
  walk_to(blocked, 2, -.35f);
  require(use(blocked, design.passage_index("dock_inner")), "cargo fixture hatch could not open");
  walk_to(blocked, 0, -3.3f);
  walk_to(blocked, 2, .62f);
  for (int i = 0; i < 120 && blocked.cargo().centre.GetX() < -1.49f; ++i) {
    blocked.step({Vec3::sAxisX(), false});
  }
  if (blocked.feet().GetX() > -1.83f) walk_to(blocked, 0, -1.90f);
  if (std::abs(blocked.cargo().centre.GetX() + 1.45f) > .24f || blocked.feet().GetX() > -1.83f)
    utils::error{}("PHY05: crate reached ({}, {}) and actor ({}, {}) during the door obstruction probe",
      blocked.cargo().centre.GetX(), blocked.cargo().centre.GetZ(), blocked.feet().GetX(), blocked.feet().GetZ());
  require(!use(blocked, design.passage_index("dock_inner")), "hatch closed on the crate");

  lab dive(design);
  walk_to(dive, 2, -.17f);
  require(use(dive, design.passage_index("dive_inner")), "dry dive lock entrance refused to open");
  require(!operate(dive, device::dive_cycle), "dive lock filled with inner hatch open");
  walk_to(dive, 0, 3.25f, true);
  require(dive.location() == design.region_index("dive_lock"), "small starboard hatch did not reach dive lock");
  const auto cycle_panel = dive.device_marker(device::dive_cycle);
  require(visible(dive, {target_kind::device, uint8_t(device::dive_cycle)}, cycle_panel.centre),
          "could not reach the dive controls");
  require(use(dive, design.passage_index("dive_inner")) && operate(dive, device::dive_cycle), "could not begin sealed fill");
  require(!use(dive, design.passage_index("dive_outer")), "outer hatch opened during fill");
  advance(dive, 440, Vec3::sZero(), true);
  require(dive.immersed() && use(dive, design.passage_index("dive_outer")), "filled dive lock did not release the outer hatch");
  require(!use(dive, design.passage_index("dive_inner")), "wet lock opened inwards");
  walk_to(dive, 0, 6.80f, true);
  require(dive.immersed() && dive.location() == region::outside, "wet hatch did not reach pool");
  require(visible(dive, {target_kind::device, uint8_t(device::head)}, dive.optic_pivot()),
          "external optic cannot be aimed at from pool");
  walk_to(dive, 0, 3.3f, true);
  require(use(dive, design.passage_index("dive_outer")) && operate(dive, device::dive_cycle), "could not begin sealed drain");
  advance(dive, 440);
  require(!dive.immersed() && use(dive, design.passage_index("dive_inner")), "dry return was blocked");
  walk_to(dive, 0, .50f, true);
  require(dive.location() == design.region_index("main"), "dry return did not reach corridor");
}

void vertical_routes(const boat_layout& design) {
  lab simulation(design);
  walk_to(simulation, 2, -.20f);
  walk_to(simulation, 0, .30f);
  require(simulation.on_ladder(), "central ladder was unreachable");
  require(use(simulation, design.passage_index("top_inner")), "inner crown hatch could not open");
  require(!use(simulation, design.passage_index("top_outer")), "both crown hatches opened");
  walk_to(simulation, 1, 3.05f);
  require(use(simulation, design.passage_index("top_inner")) && use(simulation, design.passage_index("top_outer")), "crown interlock transition failed");
  walk_to(simulation, 1, 5.65f);
  walk_to(simulation, 2, -1.95f);
  require(simulation.feet().GetY() > 5.35f, "crown hatch did not exit onto the exterior platform");
  walk_to(simulation, 2, -.20f);
  walk_to(simulation, 1, 3.03f);
  require(use(simulation, design.passage_index("top_outer")) && use(simulation, design.passage_index("top_inner")), "crown return interlock failed");
  walk_to(simulation, 1, .10f);
  walk_to(simulation, 0, -.64f);
  require(simulation.location() == design.region_index("main"), "crown return missed the central corridor");

  lab lower(design);
  walk_to(lower, 2, -.20f);
  walk_to(lower, 0, .30f);
  walk_to(lower, 1, design.lower_floor + .05f);
  require(lower.location() == design.region_index("lower_service"), "ladder did not reach the lower service deck");
  walk_to(lower, 0, 0);
  require(use(lower, design.passage_index("ballast")), "ballast hatch could not open");
  walk_to(lower, 2, -3.55f, true);
  require(lower.location() == design.region_index("ballast"), "lower service deck did not connect to ballast bay");
}

void different_layout(const boat_layout& large, const boat_layout& small) {
  require(small.radius < large.radius && small.compartments.size() == 2 && small.passages.size() == 1 &&
          !small.dock_lock && !small.wet_lock && !small.ladder, "the alternate document did not change the assembled topology");
  lab large_boat(large);
  lab small_boat(small);
  walk_to(small_boat, 2, -2.5f);
  require(use(small_boat, small.passage_index("engine")), "alternate service hatch did not open");
  walk_to(small_boat, 2, -4.3f);
  require(!small_boat.crouched() && small_boat.location() == small.region_index("engine"),
          "data-defined tall hatch did not admit a standing actor");
  require(!large_boat.opened(large.passage_index("engine")) && large_boat.feet() == large.spawn,
          "creating the small boat changed the other boat");
  require(!small_boat.optic_ready(), "absent optional equipment reported as operational");
}

void changed_document(const boat_layout& design, std::string source) {
  const std::string_view clearance = "clearance = 1.21";
  const auto place = source.find(clearance);
  require(place != std::string::npos, "engine hatch clearance missing from baseline document");
  source.replace(place, clearance.size(), "clearance = 2.08");
  const auto taller = parse_layout(source, "taller engine hatch");
  lab simulation(taller);
  walk_to(simulation, 2, -10.5f);
  walk_to(simulation, 0, 0);
  require(use(simulation, taller.passage_index("engine")), "edited engine hatch did not open");
  walk_to(simulation, 2, -13.1f);
  require(!simulation.crouched() && simulation.location() == taller.region_index("engine"),
          "editing clearance without rebuilding code did not change collision");
  require(design.passages[size_t(design.passage_index("engine"))].clearance < 1.3f,
          "the edited document changed the baseline geometry");
}

void rejects_missing_endpoint(std::string source) {
  constexpr std::string_view endpoint = "b = engine";
  const auto place = source.find(endpoint);
  require(place != std::string::npos, "missing-endpoint probe has no fixture to change");
  source.replace(place, endpoint.size(), "b = absent_room");
  try {
    parse_layout(source, "missing endpoint");
  } catch (const devils_engine::utils::critical_error& failure) {
    require(std::string_view(failure.what()).contains("compartment 'absent_room' is not declared"),
            "missing-endpoint probe failed for a different reason");
    return;
  }
  require(false, "the layout accepted a passage to an undeclared compartment");
}

void imported_decks(const boat_layout& design) {
  const auto engine = design.region_index("engine");
  const auto corridor = design.region_index("corridor");
  const auto panel = design.patch_index("high_panel");
  const auto& room = design.compartments[size_t(engine)];
  require(room.mesh && std::abs(room.mesh->capacity - 82.20f) < .01f, "incorrect enclosed volume for the bevelled hull");
  require(std::abs(room.volume_at(2) - 36.0f) < .05f && std::abs(room.depth_at(36) - 2.0f) < .01f,
          "geometry-derived water depth did not match the lower cross section");
  require(design.locate({-2.9f, 4.0f, 0}) == region::unassigned, "lookup filled the clipped corner of the volume");
  require(design.decks.size() == 2 && design.decks[0].rooms.size() == 2 && design.decks[1].rooms.size() == 1 &&
          design.decks[1].rooms[0].room == engine, "deck slice did not preserve the shared room across both levels");
  const auto& access = design.patches[size_t(panel)].access;
  require(access && access->deck == 1 && std::abs(access->feet.GetY() - 2.35f) < .01f, "repair marker is not on its service deck");

  lab simulation(design);
  advance(simulation, 600);
  require(simulation.damage(panel) == 1 && simulation.level(engine) > .1f && simulation.level(corridor) == 0,
          "imported room did not hold the initial leak");
  require(use(simulation, design.passage_index("engine")), "could not open imported fixture bulkhead");
  walk_to(simulation, 0, -1.55f);
  walk_to(simulation, 2, 1.08f);
  require(simulation.on_ladder(), "could not reach the gallery ladder");
  walk_to(simulation, 1, 2.53f);
  walk_to(simulation, 2, access->feet.GetZ());
  advance(simulation, 30);
  require(std::abs(simulation.feet().GetY() - access->feet.GetY()) < .08f && simulation.location() == engine,
          "did not stand on the imported gallery floor inside the same room");
  const target leaking{target_kind::hull, uint8_t(panel)};
  require(visible(simulation, leaking, simulation.hull_marker(panel).centre) && simulation.operated(leaking, action::repair),
          "could not repair the GLB-anchored panel from the marked deck");
  require(simulation.damage(panel) == 0 && simulation.level(corridor) > 0, "repair or overflow did not reach the shared state");
}

void rejects_open_volume(std::string source, const std::string_view path) {
  constexpr std::string_view original = "volume_node = EngineEnvelope";
  const auto place = source.find(original);
  require(place != std::string::npos, "open volume probe has no binding to change");
  source.replace(place, original.size(), "volume_node = MainWalk");
  try {
    parse_layout(source, path);
  } catch (const utils::critical_error& failure) {
    require(std::string_view(failure.what()).contains("volume 'MainWalk' is open"), "open volume failed for a different reason");
    return;
  }
  require(false, "the layout accepted an open floor mesh as a volume");
}

void coastal_boat(const boat_layout& design) {
  verify_layout(design);
  require(design.imported_shell && design.decks.size() == 1 && design.decks[0].rooms.size() == 7 &&
          design.compartments.size() == 7 && design.passages.size() == 7,
          "coastal GLB did not produce the expected route and seven map outlines");

  lab boat(design);
  const auto engine = design.region_index("engine");
  const auto electrical = design.region_index("electrical");
  require(boat.needs_repair(device::local) && !boat.running(device::pump) && boat.optic_ready(),
          "initial pump-feed fault did not preserve the independent bridge feed");
  advance(boat, 310);
  require(boat.level(engine) > .30f && boat.level(electrical) == 0, "closed machine bulkhead did not isolate the leak");

  walk_to(boat, 2, -7.05f);
  walk_to(boat, 0, -.76f);
  const target feed{target_kind::device, uint8_t(device::local)};
  require(visible(boat, feed, boat.device_marker(device::local).centre) && boat.operated(feed, action::repair) &&
          !boat.needs_repair(device::local) && boat.running(device::pump),
          "crew could not restore the pump at the authored cabinet");
  walk_to(boat, 0, -.36f);
  const auto hatch = design.passage_index("engine_door");
  require(visible(boat, {target_kind::door, uint8_t(hatch)}, design.passages[size_t(hatch)].shutter().centre) &&
          use(boat, hatch), "crew could not open the engine bulkhead from the electrical bay");
  walk_to(boat, 2, -10.9f);
  walk_to(boat, 0, -1.22f);
  for (const auto id : torn_tiles) {
    const auto tile = design.patch_index(id);
    const target leak{target_kind::hull, uint8_t(tile)};
    require(visible(boat, leak, boat.hull_marker(tile).centre), "crew could not reach the damaged hull tile");
    for (uint8_t stage = last_damage_stage; stage > 0; --stage) {
      require(boat.operated(leak, action::repair) && boat.damage(tile) == stage - 1, "hull tile repair skipped a stage");
    }
  }
  advance(boat, 400);
  require(boat.level(engine) < .02f, "repair and restored pump did not recover the engine bay");
  walk_to(boat, 0, -.36f);
  walk_to(boat, 2, 5.8f);
  const target optics{target_kind::device, uint8_t(device::optics)};
  require(visible(boat, optics, boat.device_marker(device::optics).centre) && boat.operated(optics, action::use),
          "crew could not use the bridge post after recovery");
  walk_to(boat, 2, 10.2f);
  require(boat.location() == design.region_index("stores"), "forward passage did not reach the bow stores");

  lab lock(design);
  walk_to(lock, 2, 0);
  const auto inner = design.passage_index("wet_inner");
  const auto outer = design.passage_index("wet_outer");
  require(use(lock, inner), "coastal inner lock hatch did not open");
  walk_to(lock, 0, 1.43f);
  require(use(lock, inner) && operate(lock, device::dive_cycle) && !use(lock, outer),
          "coastal wet lock failed to interlock during fill");
  advance(lock, 240);
  require(use(lock, outer), "coastal wet lock did not finish filling");
  advance(lock, 48, Vec3::sAxisX());
  require(lock.location() == design.region_index("wet"), "actor passed the small exterior hatch standing");
  walk_to(lock, 0, 3.15f, true);
  require(lock.location() == region::outside && lock.immersed(), "crouching exit did not reach the pool");
  walk_to(lock, 0, 1.40f, true);
  require(use(lock, outer) && operate(lock, device::dive_cycle), "coastal wet lock failed to begin drain");
  advance(lock, 240);
  require(!lock.immersed() && use(lock, inner), "coastal wet lock did not allow a dry return");
  walk_to(lock, 0, -.36f);
  require(lock.location() == design.region_index("transit"), "coastal diver did not return to the passage");
}

void coastal_apertures(const boat_layout& design) {
  lab engine(design);
  const auto first = design.patch_index(torn_tiles[0]);
  const auto diagonal = design.patch_index(torn_tiles[3]);
  const auto& neighbours = design.patches[size_t(first)].aperture->neighbours;
  require(!neighbours[0] && neighbours[1] == design.patch_index(torn_tiles[1]) &&
          !neighbours[2] && neighbours[3] == design.patch_index(torn_tiles[2]),
          "hull tile edge neighbours include a fixed rim or the wrong tile");
  const auto machine_room = design.region_index("engine");
  const auto bulkhead = design.passage_index("engine_door");
  const auto plating = [](const patch tile) { return target{target_kind::hull, uint8_t(tile)}; };
  require(use(engine, bulkhead), "engine bulkhead did not open for breach probe");
  walk_to(engine, 2, -9.f);
  require(use(engine, bulkhead), "engine bulkhead did not seal for breach probe");
  walk_to(engine, 2, -11.14f);
  walk_to(engine, 0, -1.22f);
  for (const auto id : torn_tiles) {
    const auto tile = design.patch_index(id);
    for (int i = 0; i < last_damage_stage; ++i) {
      require(engine.operated(plating(tile), action::repair), "plating did not return to its sealed state");
    }
    require(engine.inflow(tile) == 0, "intact plating leaked");
  }
  const auto closed_level = engine.level(machine_room);
  advance(engine, 80, -Vec3::sAxisX(), true);
  require(engine.location() == machine_room && engine.feet().GetX() > -2.24f, "actor crossed intact plating");

  require(engine.operated(plating(first), action::damage) && engine.operated(plating(diagonal), action::damage),
          "could not perforate the two hull tiles");
  const auto slit_flow = engine.inflow(first);
  advance(engine, 100, -Vec3::sAxisX(), true);
  require(slit_flow > 0 && engine.inflow(diagonal) > 0 && engine.level(machine_room) > closed_level,
          "the perforated plating did not admit water");
  require(engine.feet().GetX() > -2.24f, "crouched actor crossed perforated plating");
  require(engine.operated(plating(first), action::damage) && engine.inflow(first) > slit_flow &&
          engine.operated(plating(first), action::damage), "could not tear out the first hull tile");
  advance(engine, 60, -Vec3::sAxisX(), true);
  require(engine.feet().GetX() > -2.24f, "actor passed through one missing tile");
  require(engine.operated(plating(diagonal), action::damage) && engine.operated(plating(diagonal), action::damage),
          "could not tear out the diagonally adjacent tile");
  advance(engine, 60, -Vec3::sAxisX(), true);
  require(engine.feet().GetX() > -2.24f, "corner-touching holes acted like a passage");

  walk_to(engine, 0, -1.22f, true);
  for (const auto id : {torn_tiles[1], torn_tiles[2]}) {
    const auto tile = design.patch_index(id);
    for (int i = 0; i < last_damage_stage; ++i) {
      require(engine.operated(plating(tile), action::damage), "could not join the neighbouring holes");
    }
  }
  advance(engine, 55, -Vec3::sAxisX());
  require(!engine.crouched() && engine.feet().GetX() > -2.24f, "standing actor crossed the full breach");
  walk_to(engine, 0, -2.25f, true);
  require(!engine.operated(plating(first), action::repair) && engine.damage(first) == last_damage_stage,
          "closing the breach over an actor should be refused");
  walk_to(engine, 0, -3.25f, true);
  require(engine.location() == region::outside && engine.immersed(), "crouched actor did not reach the sea through the breach");
  walk_to(engine, 0, -1.22f, true);
  require(engine.location() == machine_room && engine.operated(plating(first), action::repair),
          "actor could not return through the breach and repair it");
  advance(engine, 65, -Vec3::sAxisX(), true);
  require(engine.feet().GetX() > -2.24f, "partially repaired plating did not restore the collision");

  lab glass(design);
  const auto window = design.patch_index("bridge_window");
  const auto bridge = design.region_index("bridge");
  const target porthole{target_kind::hull, uint8_t(window)};
  walk_to(glass, 2, 7.38f);
  walk_to(glass, 0, 1.26f);
  require(visible(glass, porthole, glass.hull_marker(window).centre), "bridge porthole is out of sight");
  require(glass.operated(porthole, action::damage) && glass.inflow(window) == 0, "the first glass fracture should stay sealed");
  advance(glass, 100);
  require(glass.level(bridge) == 0, "cracked glass admitted water");
  require(glass.operated(porthole, action::damage), "could not chip the glass pane");
  const auto chip_flow = glass.inflow(window);
  advance(glass, 100);
  require(chip_flow > 0 && glass.level(bridge) > 0, "chipped porthole did not admit water");
  require(glass.operated(porthole, action::damage) && glass.inflow(window) > chip_flow, "shattered porthole had no open-water flow");
  advance(glass, 80, Vec3::sAxisX(), true);
  require(glass.feet().GetX() < 2.24f, "actor passed through the shattered porthole");
  walk_to(glass, 0, 1.26f, true);
  require(glass.operated(porthole, action::repair) && glass.operated(porthole, action::repair) &&
          glass.damage(window) == 1 && glass.inflow(window) == 0 && glass.operated(porthole, action::repair),
          "repairing the shattered porthole did not restore the seal");
}

}
}

int main(const int argc, const char* const* argv) {
  using namespace devils_engine::phy05;
  require(argc == 4, "expected alternate, gallery and coastal TAVL fixture paths");
  const auto source = read_layout_source();
  const auto design = parse_layout(source, "layout/capsule");
  const auto small = parse_layout(read_layout_source(argv[1]), argv[1]);
  const auto imported_source = read_layout_source(argv[2]);
  const auto imported = parse_layout(imported_source, argv[2]);
  const auto coastal = parse_layout(read_layout_source(argv[3]), argv[3]);
  const runtime jolt;
  geometry(design);
  flood_and_power(design);
  lock_cycles(design);
  vertical_routes(design);
  different_layout(design, small);
  changed_document(design, source);
  rejects_missing_endpoint(source);
  imported_decks(imported);
  rejects_open_volume(imported_source, argv[2]);
  coastal_boat(coastal);
  coastal_apertures(coastal);
  std::cout << "PHY05 verified: layouts, decks, power and locks, staged plating and porthole damage\n";
}
