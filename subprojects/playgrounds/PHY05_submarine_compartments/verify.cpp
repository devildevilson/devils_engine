#include "lab.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <iostream>
#include <numbers>
#include <ranges>

#include "devils_engine/utils/error.h"

namespace devils_engine::phy05 {
namespace {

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

template <typename Done>
void advance_until(lab& simulation, const int limit, const Done done, const std::string_view message,
                   const Vec3 motion = Vec3::sZero(), const bool low = false) {
  for (int i = 0; i < limit; ++i) {
    if (done()) return;
    simulation.step({motion, low});
  }
  require(done(), message);
}

// Ячейка обшивки, центр которой ближе всего к точке; проверка ждёт её в пределах `tolerance`.
tile cell_at(const boat_layout& design, const Vec3 point, const float tolerance = .1f) {
  const auto& grid = design.plating;
  size_t best = 0;
  float distance = 1e9f;
  for (size_t i = 0; i < grid.size(); ++i) {
    const float d = (grid.centre(tile(i)) - point).Length();
    if (d < distance) {
      distance = d;
      best = i;
    }
  }
  require(distance < tolerance, "no hull cell at the expected place");
  return tile(best);
}

target plate(const tile which) { return {target_kind::tile, uint32_t(which)}; }

bool neighbour(const boat_layout& design, const tile a, const tile b) {
  std::vector<tile> around;
  design.plating.neighbours(a, around);
  return std::ranges::find(around, b) != around.end();
}

std::vector<tile> damaged(const lab& simulation, const bool holes_only = false) {
  std::vector<tile> result;
  for (const auto& entry : simulation.leaks()) {
    if (holes_only && entry.crack) continue;
    result.insert(result.end(), entry.cells.begin(), entry.cells.end());
  }
  return result;
}

// Заварить всё повреждённое. Дыра закрывается от краёв, поэтому обход повторяется, пока
// сварка продвигается. Возвращает число ячеек, которые заварить не дали.
size_t weld_all(lab& simulation) {
  for (;;) {
    const auto left = damaged(simulation);
    if (left.empty()) return 0;
    bool progress = false;
    for (const auto cell : left) {
      progress = simulation.operated(plate(cell), action::repair) || progress;
    }
    if (!progress) return left.size();
  }
}

void seal(lab& simulation) {
  require(weld_all(simulation) == 0, "the hull plating did not return to its sealed state");
}

// Обшивку проверяет инструмент (сквозь настил), остальное — руки.
bool visible(const lab& simulation, const target item, const Vec3 point) {
  const auto selected = simulation.aim(simulation.eye(), (point - simulation.eye()).Normalized(), item.kind == target_kind::tile);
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
          !small.dock_lock && !small.wet_lock && small.ladders.empty(), "the alternate document did not change the assembled topology");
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

void changed_document(std::string source) {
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
}

// Отказ загрузчика: замена `from` на `to` в документе должна дать критическую ошибку с `expected`.
void rejects(std::string source, const std::string_view path, const std::string_view from, const std::string_view to,
             const std::string_view expected, const std::string_view what) {
  const auto place = source.find(from);
  require(place != std::string::npos, std::format("{} probe has no fixture to change", what));
  source.replace(place, from.size(), to);
  try {
    parse_layout(source, path);
  } catch (const utils::critical_error& failure) {
    require(std::string_view(failure.what()).contains(expected), std::format("{} probe failed for a different reason: {}",
                                                                             what, failure.what()));
    return;
  }
  require(false, std::format("the layout accepted {}", what));
}

// Резак режет обшивку, а не устройства: щит питания после него цел.
void torch_spares_devices(const boat_layout& design) {
  lab simulation(design);
  const target relay{target_kind::device, uint8_t(device::relay)};
  require(!simulation.operated(relay, action::cut), "the torch acted on the power relay");
  require(simulation.operated(relay, action::damage) && simulation.operated(relay, action::repair),
          "the power relay was not intact after the torch or could not be broken and repaired");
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
  verify_layout(design);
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
    require(std::string_view(failure.what()).contains("volume 'MainWalk' part 0") &&
            std::string_view(failure.what()).contains("is not closed"), "open volume failed for a different reason");
    return;
  }
  require(false, "the layout accepted an open floor mesh as a volume");
}

// Центр авторского удара по борту машинного отделения (coastal_boat.tavl).
constexpr float breach_x = -2.24f, breach_y = .55f, breach_z = -11.18f, breach_radius = .6f;

std::vector<tile> engine_holes(const lab& simulation, const region engine) {
  std::vector<tile> result;
  for (const auto& entry : simulation.leaks()) {
    if (!entry.crack && entry.inner == engine) result.insert(result.end(), entry.cells.begin(), entry.cells.end());
  }
  return result;
}

// Дырявая ячейка у края пробоины, ближе всех к оси человека.
tile rim_by_actor(const boat_layout& design, const lab& simulation) {
  const auto low = simulation.feet() + Vec3(0, .15f, 0);
  const auto high = simulation.feet() + Vec3(0, .85f, 0);
  std::optional<tile> best;
  float distance = 1e9f;
  std::vector<tile> around;
  for (const auto cell : damaged(simulation, true)) {
    design.plating.neighbours(cell, around);
    if (std::ranges::all_of(around, [&](const tile t) { return simulation.state(t) == plating::holed; })) continue;
    const auto p = design.plating.centre(cell);
    const float y = std::clamp(p.GetY(), low.GetY(), high.GetY());
    const float d = (p - Vec3(low.GetX(), y, low.GetZ())).Length();
    if (d < distance) {
      distance = d;
      best = cell;
    }
  }
  require(best.has_value(), "the breach has no rim cell");
  return *best;
}

void coastal_boat(const boat_layout& design) {
  verify_layout(design);
  require(design.imported_shell && design.decks.size() == 1 && design.decks[0].rooms.size() == 7 &&
          design.compartments.size() == 7 && design.passages.size() == 7,
          "coastal GLB did not produce the expected route and seven map outlines");
  const auto engine = design.region_index("engine");
  const auto electrical = design.region_index("electrical");
  const auto& grid = design.plating;
  require(grid.step == .125f && grid.size() > 20000, "coastal hull is not covered by the 0.125 m plating grid");

  lab boat(design);
  const auto torn = engine_holes(boat, engine);
  const Vec3 hit(breach_x, breach_y, breach_z);
  size_t inside = 0;
  for (size_t i = 0; i < grid.size(); ++i) {
    inside += (grid.centre(tile(i)) - hit).Length() <= breach_radius;
  }
  require(!torn.empty() && torn.size() == inside && boat.open_cells() == torn.size(),
          "the authored hit did not hole exactly the engine cells within its radius");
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
  const target hatch_target{target_kind::door, uint8_t(hatch)};
  require(visible(boat, hatch_target, design.passages[size_t(hatch)].shutter().centre) && use(boat, hatch),
          "crew could not open the engine bulkhead from the electrical bay");
  // Машинное заливает быстрее, чем откачивает насос: вода из открытого люка сбивает с ног у
  // проёма и уносит от него. Сбитый ничего не делает; поднявшись вне струи, закрывает люк.
  advance_until(boat, 240, [&] { return boat.knocked_down(); }, "the outflow of the flooding engine bay did not knock the crew down",
                -Vec3::sAxisZ());
  const float fallen = boat.feet().GetZ();
  std::cout << std::format("Knockdown | shallow hatch: {:.0f} N at {:.2f} m from the opening, outflow {:.2f} m³/s\n", boat.jet_force(),
                           fallen - design.passages[size_t(hatch)].centre.GetZ(), std::abs(boat.door_flow(hatch)));
  require(boat.jet_force() > design.knockdown && !use(boat, hatch), "a knocked-down crew member operated the hatch");
  advance_until(boat, 600, [&] { return !boat.knocked_down(); }, "the crew never got up beside the open hatch");
  require(boat.feet().GetZ() > fallen + .2f && boat.jet_force() < design.knockdown, "the outflow did not carry the crew away from the hatch");
  require(use(boat, hatch) && !boat.opened(hatch), "the crew could not close the hatch after getting up");

  // Заваривают изнутри, войдя до затопления, и сбоку от пробоины, вдоль обшивки: струя бьёт
  // поперёк отсека и туда не достаёт.
  lab repair(design);
  seal(repair);
  walk_to(repair, 2, -7.05f);
  walk_to(repair, 0, -.76f);
  require(repair.operated(feed, action::repair) && repair.running(device::pump), "the welder could not restore the pump");
  walk_to(repair, 0, -.36f);
  require(use(repair, hatch), "the welder could not open the engine bulkhead");
  walk_to(repair, 2, -9.f);
  require(use(repair, hatch) && !repair.opened(hatch), "the engine bulkhead did not close behind the welder");
  // Сварщик стоит у обшивки в 1,1 м от середины пробоины: оттуда он дотягивается до каждой
  // её ячейки, а переход на другую сторону — через струю.
  walk_to(repair, 2, breach_z + 1.1f);
  walk_to(repair, 0, -1.85f);
  repair.strike(hit, breach_radius);
  advance(repair, 30);
  require(repair.level(engine) > 0 && !repair.knocked_down() && repair.jet_force() == 0 &&
          std::ranges::any_of(repair.jets(), [](const jet& stream) { return !stream.spray; }),
          "the breach jet reached the welder standing beside it along the hull");
  // Ячейки ниже настила видны сквозь него: настил прозрачен для инструмента.
  size_t below = 0;
  std::vector<tile> seen;
  for (const auto& entry : repair.leaks()) {
    if (entry.inner != engine) continue;
    for (const auto cell : entry.cells) {
      if (!visible(repair, plate(cell), grid.centre(cell))) continue;
      seen.push_back(cell);
      below += grid.centre(cell).GetY() < 0;
    }
  }
  require(seen.size() == damaged(repair).size(), "the welder could not reach every damaged cell from beside the breach");
  require(below > 0, "the breach probe never aimed below the decking");
  require(weld_all(repair) == 0 && repair.leaks().empty(), "welding from the edge did not close the breach");
  advance_until(repair, 3000, [&] { return repair.level(engine) < .02f; }, "repair and restored pump did not recover the engine bay");
  walk_to(repair, 0, -.36f);
  walk_to(repair, 2, -9.f);
  require(use(repair, hatch), "the engine bulkhead did not open after the repair");
  walk_to(repair, 2, 5.8f);
  const target optics{target_kind::device, uint8_t(device::optics)};
  require(visible(repair, optics, repair.device_marker(device::optics).centre) && repair.operated(optics, action::use),
          "crew could not use the bridge post after recovery");
  walk_to(repair, 2, 10.2f);
  require(repair.location() == design.region_index("stores"), "forward passage did not reach the bow stores");

  lab lock(design);
  seal(lock);
  walk_to(lock, 2, 0);
  const auto inner = design.passage_index("wet_inner");
  const auto outer = design.passage_index("wet_outer");
  require(use(lock, inner), "coastal inner lock hatch did not open");
  walk_to(lock, 0, 1.43f);
  require(use(lock, inner) && operate(lock, device::dive_cycle) && !use(lock, outer),
          "coastal wet lock failed to interlock during fill");
  advance(lock, 240);
  require(use(lock, outer), "coastal wet lock did not finish filling");
  // Камера наполняется до уровня моря (глубина над её полом, а не над нулём лодки), иначе
  // открытый наружный люк — пробоина с напором.
  {
    const auto& chamber = design.compartments[size_t(design.region_index("wet"))];
    const float sea = std::min(design.surface(), chamber.top);
    require(std::abs(chamber.floor + lock.level(design.region_index("wet")) - sea) < .03f,
            "the filled wet lock is not at sea level when the outer hatch opens");
  }
  // В воде человек лежит и проходит малый люк головой вперёд, без приседа.
  walk_to(lock, 0, 3.15f);
  require(lock.location() == region::outside && lock.immersed() && lock.swimming(), "the swimmer did not leave through the small hatch");
  walk_to(lock, 0, 1.40f, true);
  require(use(lock, outer) && operate(lock, device::dive_cycle), "coastal wet lock failed to begin drain");
  advance(lock, 240);
  require(!lock.immersed() && use(lock, inner), "coastal wet lock did not allow a dry return");
  walk_to(lock, 0, -.36f);
  require(lock.location() == design.region_index("transit"), "coastal diver did not return to the passage");
}

// Сетка обшивки: стык, переборка, отсутствие диагоналей, герметичность, закон расхода, струи.
void coastal_plating(const boat_layout& design) {
  const auto engine = design.region_index("engine");
  const auto electrical = design.region_index("electrical");
  const auto& grid = design.plating;
  const float half = grid.step / 2;
  const auto aft = cell_at(design, {-2.24f, .8f, -8.3f - half});
  const auto fore = cell_at(design, {-2.24f, .8f, -8.3f + half});
  require(grid.strip(aft).inner == engine && grid.strip(fore).inner == electrical &&
          grid.strip(aft).outer == region::outside && neighbour(design, aft, fore),
          "cells across the engine bulkhead are not edge neighbours feeding different rooms");

  // Диагональ: ячейка, соседняя с верхним и боковым соседями, но не с исходной.
  std::vector<tile> around;
  grid.neighbours(aft, around);
  const auto base = grid.centre(aft);
  const auto up = *std::ranges::max_element(around, {}, [&](const tile t) { return grid.centre(t).GetY(); });
  const auto along = *std::ranges::min_element(around, {}, [&](const tile t) { return grid.centre(t).GetZ(); });
  require(grid.centre(up).GetY() > base.GetY() + half && grid.centre(along).GetZ() < base.GetZ() - half,
          "the engine side cell has no upper and aft neighbours");
  const auto diagonal = cell_at(design, grid.centre(up) + grid.centre(along) - base);
  require(neighbour(design, up, diagonal) && neighbour(design, along, diagonal) && !neighbour(design, aft, diagonal),
          "corner-touching cells were joined as neighbours");

  // Переборка — тоже ячейки, кроме выреза двери.
  const auto& door = design.passages[size_t(design.passage_index("engine_door"))];
  const auto shutter = door.shutter();
  size_t bulkhead = 0;
  std::optional<tile> lowest;
  for (size_t i = 0; i < grid.size(); ++i) {
    const auto& strip = grid.strip(tile(i));
    const bool between = (strip.inner == engine && strip.outer == electrical) || (strip.inner == electrical && strip.outer == engine);
    if (!between) continue;
    ++bulkhead;
    const auto local = shutter.rotation.Conjugated() * (grid.centre(tile(i)) - shutter.centre);
    const auto span = local.Abs() - shutter.half;
    require(!(span.GetX() < 0 && span.GetY() < 0), "the engine door cutout is covered by bulkhead cells");
    if (!lowest || grid.centre(tile(i)).GetY() < grid.centre(*lowest).GetY()) lowest = tile(i);
  }
  require(bulkhead > 100 && lowest, "the engine bulkhead is not made of plating cells");

  lab hull(design);
  seal(hull);
  advance(hull, 120);
  require(hull.level(engine) == 0 && hull.level(electrical) == 0 && hull.jets().empty() && hull.open_cells() == 0,
          "intact plated hull leaked");

  // Одна дырявая ячейка у стыка течёт в свой отсек по Q = Cd·A·√(2g·Δh).
  require(hull.operated(plate(fore), action::damage) && hull.state(fore) == plating::cracked &&
          hull.operated(plate(fore), action::damage) && hull.state(fore) == plating::holed &&
          !hull.operated(plate(fore), action::damage), "a hull cell did not go intact → cracked → holed");
  advance(hull, 1);
  float low = 1e9f, high = -1e9f;
  for (const auto p : grid.corners(fore)) {
    low = std::min(low, p.GetY());
    high = std::max(high, p.GetY());
  }
  const float middle = (low + std::min(high, design.surface())) / 2;
  const float expected = design.discharge * grid.area(fore) * std::sqrt(2 * gravity_acceleration * (design.surface() - middle));
  require(high < design.surface() && std::abs(hull.inflow(fore) - expected) < .001f * expected,
          "cell inflow does not follow the orifice law");
  advance(hull, 200);
  require(hull.level(electrical) > 0 && hull.level(engine) == 0, "the joint cell leaked into the wrong compartment");
  require(hull.jets().size() == 1 && hull.jets()[0].axis.GetX() > .99f && !hull.jets()[0].spray &&
          (hull.jets()[0].mouth - grid.centre(fore)).Length() < .1f, "the leak has no inward jet at its hole");

  // Трещина сочится брызгами: расход в разы меньше дыры, струя не толкает.
  lab crack(design);
  seal(crack);
  require(crack.operated(plate(fore), action::damage), "could not crack the joint cell");
  advance(crack, 1);
  require(crack.inflow(fore) > 0 && crack.inflow(fore) < expected / 20, "a crack did not seep at a fraction of a hole");
  require(crack.jets().size() == 1 && crack.jets()[0].spray, "a crack produced a pushing jet");
  require(crack.operated(plate(fore), action::repair) && crack.state(fore) == plating::welded &&
          !crack.operated(plate(fore), action::repair), "a crack did not weld into a seam");
  advance(crack, 10);
  require(crack.leaks().empty() && crack.jets().empty(), "a welded seam still leaked");

  // Дыра в переборке переливает воду из затопленного машинного в электрический.
  lab wall(design);
  advance(wall, 400);
  require(wall.level(engine) > .3f && wall.level(electrical) == 0, "the authored breach did not flood the engine bay");
  require(wall.operated(plate(*lowest), action::damage) && wall.operated(plate(*lowest), action::damage),
          "could not hole the bottom of the bulkhead");
  advance(wall, 100);
  const bool crossed = std::ranges::any_of(wall.leaks(), [&](const hull_leak& entry) {
    return entry.cells.size() == 1 && entry.cells[0] == *lowest && entry.flow != 0;
  });
  require(crossed && wall.level(electrical) > 0, "a bulkhead hole did not pass water between compartments");
}

// Течь узнаётся по своим ячейкам: заваренный край не делает её новой пробоиной с первичным напором.
void leak_keeps_age(const boat_layout& design) {
  const auto engine = design.region_index("engine");
  lab boat(design);
  boat.strike(Vec3(breach_x, breach_y, breach_z), breach_radius);
  advance(boat, int(2 * design.handling.surge_s / tick_seconds));
  const auto holes = engine_holes(boat, engine);
  require(!holes.empty(), "the leak age probe has no breach");
  require(boat.operated(plate(std::ranges::min(holes)), action::repair), "could not weld the first cell of the breach");
  advance(boat, 1);
  require(!boat.jets().empty() && std::ranges::all_of(boat.jets(), [&](const jet& stream) { return stream.age > design.handling.surge_s; }),
          "welding the edge of a breach turned it into a fresh surge");
}

void coastal_breach(const boat_layout& design) {
  const auto machine_room = design.region_index("engine");
  const Vec3 hit(breach_x, breach_y, breach_z);
  const auto centre = cell_at(design, hit);
  const auto bulkhead = design.passage_index("engine_door");
  const auto enter = [&](lab& simulation) {
    seal(simulation);
    require(use(simulation, bulkhead), "engine bulkhead did not open for breach probe");
    walk_to(simulation, 2, -9.f);
    require(use(simulation, bulkhead), "engine bulkhead did not seal for breach probe");
    walk_to(simulation, 2, breach_z);
    walk_to(simulation, 0, -1.22f);
  };

  // Мелко: струя пробоины отталкивает присевшего человека от борта.
  lab shallow(design);
  enter(shallow);
  shallow.strike(hit, breach_radius);
  advance(shallow, 60, -Vec3::sAxisX(), true);
  const float pool_flow = shallow.inflow(centre);
  require(pool_flow > 0 && shallow.feet().GetX() > breach_x + .1f, "the shallow breach jet did not hold the crew back");

  // Проходимость — геометрия: море ниже пробоины, струи нет.
  auto dry_design = design;
  dry_design.outer_water = -.5f;
  lab engine(dry_design);
  enter(engine);
  advance(engine, 80, -Vec3::sAxisX(), true);
  require(engine.location() == machine_room && engine.feet().GetX() > breach_x, "actor crossed intact plating");
  require(engine.operated(plate(centre), action::damage) && engine.operated(plate(centre), action::damage),
          "could not hole a single cell");
  advance(engine, 60, -Vec3::sAxisX(), true);
  require(engine.feet().GetX() > breach_x, "a single holed cell acted like a passage");

  engine.strike(hit, breach_radius);
  walk_to(engine, 0, -1.22f);
  require(!engine.operated(plate(centre), action::repair), "welding started in the middle of the breach");
  advance(engine, 55, -Vec3::sAxisX());
  require(!engine.crouched() && engine.feet().GetX() > breach_x, "standing actor crossed the full breach");
  walk_to(engine, 0, breach_x - .01f, true);
  const auto under = rim_by_actor(design, engine);
  require(!engine.operated(plate(under), action::repair) && engine.state(under) == plating::holed,
          "welding the breach over an actor should be refused");
  walk_to(engine, 0, -1.22f, true);
  require(engine.location() == machine_room && weld_all(engine) == 0, "actor could not step back and weld the breach");
  advance(engine, 65, -Vec3::sAxisX(), true);
  require(engine.feet().GetX() > breach_x, "welded plating did not restore the collision");

  // Когда отсек сравнялся с морем, струи нет: присевший выплывает в пробоину и возвращается.
  advance_until(shallow, 3000, [&] { return std::ranges::none_of(shallow.jets(), [](const jet& j) { return !j.spray; }); },
                "the shallow engine bay never levelled with the sea");
  // Струя могла сбить присевшего и отнести вдоль борта: сначала — напротив пробоины.
  walk_to(shallow, 0, -1.22f, true);
  walk_to(shallow, 2, breach_z, true);
  walk_to(shallow, 0, -3.25f, true);
  require(shallow.location() == region::outside && shallow.immersed(), "crouched actor did not reach the sea through the breach");
  walk_to(shallow, 0, -1.22f, true);
  require(shallow.location() == machine_room && weld_all(shallow) == 0, "actor could not swim back and weld the breach");

  // На 100 м струя пробоины не даёт подойти, пока отсек не заполнится.
  auto deep_design = design;
  deep_design.depth = 100;
  lab deep(deep_design);
  deep.wear(0);
  seal(deep);
  require(use(deep, bulkhead), "engine bulkhead did not open at depth");
  walk_to(deep, 2, -9.f);
  require(use(deep, bulkhead), "engine bulkhead did not seal at depth");
  walk_to(deep, 2, breach_z);
  walk_to(deep, 0, -1.22f);
  deep.strike(hit, breach_radius);
  advance(deep, 20, -Vec3::sAxisX(), true);
  require(deep.inflow(centre) > 0 && deep.feet().GetX() > -1.0f, "the deep jet did not push the crew away from the breach");
  require(deep.inflow(centre) > 4 * pool_flow, "the deep breach did not outflow the pool one");
  advance_until(deep, 600, [&] { return deep.jets().empty(); }, "the deep compartment never filled", -Vec3::sAxisX(), true);
  const auto& room = deep_design.compartments[size_t(machine_room)];
  require(deep.level(machine_room) > room.top - room.floor - .01f && deep.level(design.region_index("electrical")) == 0,
          "the deep breach did not flood exactly the engine bay");
  walk_to(deep, 0, -1.22f, true);
  walk_to(deep, 2, breach_z, true);
  walk_to(deep, 0, -3.25f, true);
  require(deep.location() == region::outside, "the crew could not leave through the breach after the bay filled");
}

// Мелкий предмет снаружи затягивает в одну дырявую ячейку, ящик остаётся снаружи.
void coastal_items(const boat_layout& design) {
  const auto machine_room = design.region_index("engine");
  const auto& grid = design.plating;
  const auto middle = cell_at(design, {breach_x, breach_y, breach_z});
  lab sea(design);
  seal(sea);
  require(sea.item() && sea.operated(plate(middle), action::damage) && sea.operated(plate(middle), action::damage),
          "could not hole the cell for the item probe");
  const auto mouth = grid.centre(middle);
  const auto outward = grid.outward(middle);
  sea.toss(mouth + outward * .35f, Vec3::sZero());
  sea.toss(mouth + outward * .45f + Vec3(0, 0, .9f), Vec3::sZero(), true);
  advance(sea, 180);
  require(design.locate(sea.item()->centre) == machine_room, "the inflow did not carry the small item through the hole");
  require(design.locate(sea.cargo().centre) != machine_room, "the crate passed through a single-cell hole");

  lab glass(design);
  const auto window = design.patch_index("bridge_window");
  const auto bridge = design.region_index("bridge");
  const target porthole{target_kind::hull, uint8_t(window)};
  seal(glass);
  walk_to(glass, 2, 7.38f);
  walk_to(glass, 0, 1.26f);
  require(visible(glass, porthole, glass.hull_marker(window).centre), "bridge porthole is out of sight");
  require(glass.operated(porthole, action::damage), "could not crack the glass pane");
  advance(glass, 1);
  require(glass.inflow(window) == 0, "the first glass fracture should stay sealed");
  advance(glass, 100);
  require(glass.level(bridge) == 0, "cracked glass admitted water");
  require(glass.operated(porthole, action::damage), "could not chip the glass pane");
  advance(glass, 1);
  const auto chip_flow = glass.inflow(window);
  advance(glass, 100);
  require(chip_flow > 0 && glass.level(bridge) > 0, "chipped porthole did not admit water");
  // Струя скола может сбить с ног: кукла встаёт сама. К иллюминатору возвращаются, когда
  // первичный напор кончился.
  advance(glass, int(design.handling.surge_s / tick_seconds));
  advance_until(glass, 600, [&] { return !glass.knocked_down(); }, "the crew did not get up after the chipped porthole jet");
  walk_to(glass, 2, 7.38f);
  walk_to(glass, 0, 1.26f);
  require(glass.operated(porthole, action::damage), "could not shatter the glass pane");
  advance(glass, 1);
  require(glass.inflow(window) > chip_flow, "shattered porthole had no open-water flow");
  // Струя разбитого иллюминатора сбивает с ног и уносит куклу к другому борту; встав, человек
  // подходит к иллюминатору сбоку, вдоль обшивки.
  bool fell = false;
  for (int i = 0; i < 80; ++i) {
    glass.step({Vec3::sAxisX(), true});
    fell = fell || glass.knocked_down();
  }
  require(glass.feet().GetX() < 2.24f, "actor passed through the shattered porthole");
  require(fell, "the shattered porthole jet did not knock the crew down");
  walk_to(glass, 2, 6.5f, true);
  walk_to(glass, 0, 1.26f, true);
  advance(glass, 70);
  require(!glass.knocked_down(), "the crew could not get up beside the porthole jet");
  require(glass.operated(porthole, action::repair) && glass.operated(porthole, action::repair) &&
          glass.damage(window) == 1 && glass.operated(porthole, action::repair) && glass.damage(window) == 0,
          "repairing the shattered porthole did not restore the seal");
}

// Резак: замкнутый разрез в переборке выпадает куском целиком, через проём проходят в соседний
// отсек при закрытой двери. Пока контур не замкнут, середина держится.
void coastal_cut(const boat_layout& design) {
  const auto engine = design.region_index("engine");
  const auto electrical = design.region_index("electrical");
  const auto& grid = design.plating;
  constexpr float x0 = .6f, x1 = 1.5f, y0 = 0, y1 = 1.2f;
  std::vector<tile> border, inside;
  for (size_t i = 0; i < grid.size(); ++i) {
    const auto& strip = grid.strip(tile(i));
    if (!((strip.inner == engine && strip.outer == electrical) || (strip.inner == electrical && strip.outer == engine))) continue;
    const auto p = grid.centre(tile(i));
    if (p.GetX() < x0 || p.GetX() > x1 || p.GetY() < y0 || p.GetY() > y1) continue;
    const bool edge = p.GetX() < x0 + grid.step || p.GetX() > x1 - grid.step || p.GetY() < y0 + grid.step || p.GetY() > y1 - grid.step;
    (edge ? border : inside).push_back(tile(i));
  }
  require(border.size() > 20 && inside.size() > 30, "the bulkhead has no room for the cut probe");
  // Последним режется не угол: угловая ячейка рамки середину с переборкой не связывает.
  const auto bridge = std::ranges::find_if(border, [&](const tile t) {
    return std::ranges::any_of(inside, [&](const tile in) { return neighbour(design, t, in); }); });
  require(bridge != border.end(), "the cut frame does not touch its middle");
  std::iter_swap(bridge, border.end() - 1);
  lab saw(design);
  seal(saw);
  walk_to(saw, 2, -7.05f);
  walk_to(saw, 0, (x0 + x1) / 2);
  for (size_t i = 0; i + 1 < border.size(); ++i) {
    require(saw.operated(plate(border[i]), action::cut) && saw.state(border[i]) == plating::holed, "the torch did not cut a cell");
  }
  require(std::ranges::none_of(inside, [&](const tile t) { return saw.state(t) == plating::holed; }),
          "the bulkhead piece fell before the cut was closed");
  require(saw.operated(plate(border.back()), action::cut) &&
          std::ranges::all_of(inside, [&](const tile t) { return saw.state(t) == plating::holed; }),
          "closing the cut did not drop the piece");
  require(!saw.opened(design.passage_index("engine_door")), "the probe needs the engine door closed");
  walk_to(saw, 2, -9.0f, true);
  require(saw.location() == engine, "the crew could not pass through the cut opening");
}

// Пловец лежит: проходит дыру ⌀ 0,7 м, в которую не пролезть и присевшему (тому нужен ⌀ 1,1 м),
// и не проходит ⌀ 0,36 м.
// На глубине отсек заполняется за секунды: проходимость — геометрия, не напор.
void coastal_swimmer(const boat_layout& shallow) {
  auto design = shallow;
  design.depth = 100;
  const auto engine = design.region_index("engine");
  for (const auto& [radius, passes] : {std::pair{.35f, true}, std::pair{.18f, false}}) {
    lab pool(design);
    pool.wear(0);
    seal(pool);
    const auto bulkhead = design.passage_index("engine_door");
    require(use(pool, bulkhead), "engine bulkhead did not open for the swimmer probe");
    walk_to(pool, 2, -9.f);
    require(use(pool, bulkhead), "engine bulkhead did not seal for the swimmer probe");
    walk_to(pool, 2, breach_z);
    walk_to(pool, 0, -1.22f);
    pool.strike({breach_x, .5f, breach_z}, radius);
    advance(pool, 1);
    advance_until(pool, 6000, [&] { return std::ranges::none_of(pool.jets(), [](const jet& j) { return !j.spray; }); },
                  "the engine bay never levelled with the pool");
    // Напор мог сбить с ног и отнести: сначала — напротив дыры.
    advance_until(pool, 600, [&] { return !pool.knocked_down(); }, "the crew did not get up in the levelled engine bay");
    walk_to(pool, 0, -1.22f);
    walk_to(pool, 2, breach_z);
    advance(pool, 240, -Vec3::sAxisX());
    require((pool.location() == region::outside) == passes,
            passes ? "the swimmer did not pass a 0.7 m hole head first" : "the swimmer passed a hole narrower than the body");
    if (!passes) continue;
    // Снаружи пловец мог упереться, встать и опуститься: сначала — на высоту дыры.
    walk_to(pool, 1, .5f - .495f);
    walk_to(pool, 0, -1.22f);
    require(pool.location() == engine, "the swimmer did not return through the hole");
  }
}

// Закрытая обычная дверь держит воду; открытая — отверстие размером с проём по закону отверстия.
// Узор удара: детерминирован от seed, край ядра неровный, лучи трещин уходят дальше пояса,
// скребок — полоса вдоль хода, лепестки внутреннего взрыва наружу.
void round_patterns(const boat_layout& design) {
  const auto& grid = design.plating;
  const auto profile = [&](const std::string_view id) {
    const auto it = std::ranges::find(design.profiles, id, &impact_profile::id);
    require(it != design.profiles.end(), "the round hull does not declare the impact profile");
    return size_t(it - design.profiles.begin());
  };
  const Vec3 side(1.6f, .75f, .6f);
  const auto states = [&](const lab& simulation) {
    std::vector<plating> result(grid.size());
    for (size_t i = 0; i < grid.size(); ++i) {
      result[i] = simulation.state(tile(i));
    }
    return result;
  };
  const auto blast = profile("near_blast");
  lab first(design), again(design), other(design);
  for (auto* simulation : {&first, &again, &other}) {
    seal(*simulation);
  }
  const auto start = std::chrono::steady_clock::now();
  first.strike(side, blast, 7);
  const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
  again.strike(side, blast, 7);
  other.strike(side, blast, 8);
  require(states(first) == states(again) && states(first) != states(other), "the impact pattern is not a function of its seed");

  // Неровность края: самая дальняя дыра против самой близкой целой ячейки. У круга-пробы того же
  // среднего радиуса разница — только дискретность сетки.
  const auto& p = design.profiles[blast];
  struct measure {
    float hole_far = 0, solid_near = 1e9f, crack_far = 0;
    size_t holes = 0, cracks = 0;
  };
  const auto measured = [&](const lab& simulation) {
    measure m;
    for (size_t i = 0; i < grid.size(); ++i) {
      const float distance = (grid.centre(tile(i)) - side).Length();
      const auto state = simulation.state(tile(i));
      if (state == plating::holed) {
        m.hole_far = std::max(m.hole_far, distance);
        ++m.holes;
      } else {
        m.solid_near = std::min(m.solid_near, distance);
      }
      if (state == plating::cracked) {
        m.crack_far = std::max(m.crack_far, distance);
        ++m.cracks;
      }
    }
    return m;
  };
  lab disc(design);
  seal(disc);
  disc.strike(side, p.core);
  const auto round = measured(disc);
  const auto [hole_far, solid_near, crack_far, holes, cracks] = measured(first);
  require(holes > 20 && hole_far - solid_near > round.hole_far - round.solid_near + grid.step, "the blast hole is a disc, not a ragged core");
  require(crack_far > p.core * (1 + p.wobble) + p.rim + 2 * grid.step, "the crack rays did not run past the crack belt");
  require(first.impacts().size() == design.hits.size() + 1 && !first.impacts().back().outward, "the near blast did not record inward petals");

  // Скребок вдоль лодки: протяжённость повреждения вдоль хода втрое больше, чем поперёк.
  lab scrape(design);
  seal(scrape);
  scrape.strike(side, profile("scrape"), 3, Vec3::sAxisZ());
  float along = 0, across = 0;
  for (size_t i = 0; i < grid.size(); ++i) {
    // После `seal` авторские удары — швы; скребок оставляет трещины и дыры.
    const auto state = scrape.state(tile(i));
    if (state != plating::cracked && state != plating::holed) continue;
    const auto rel = grid.centre(tile(i)) - side;
    along = std::max(along, std::abs(rel.GetZ()));
    across = std::max(across, std::abs(rel.GetY()));
  }
  require(along > 3 * across && along >= design.profiles[profile("scrape")].stretch / 2, "the rock scrape is not a long strip along its run");

  lab inside(design);
  seal(inside);
  inside.strike(side, profile("inner_blast"), 1);
  require(inside.impacts().back().outward && inside.open_cells() > 0,
          "the internal blast did not record outward petals");
  std::cout << std::format("Impact patterns | near blast: {} holed, {} cracked, hole reach {:.2f} m, rays to {:.2f} m | "
                           "scrape {:.2f} × {:.2f} m | stamp {:.2f} ms\n", holes, cracks, hole_far, crack_far, 2 * along, 2 * across, ms);
}

void round_doors(const boat_layout& design) {
  const auto aft = design.region_index("aft");
  const auto mid = design.region_index("mid");
  const auto door = design.passage_index("aft_door");
  const auto& frame = design.passages[size_t(door)];
  lab boat(design);
  // Кормовой насос откачал бы приток через дверь быстрее, чем он идёт: здесь меряется дверь.
  require(operate(boat, device::pump) && !boat.running(device::pump), "the aft pump did not stop");
  require(use(boat, door) && !boat.opened(door), "the aft door did not close");
  advance(boat, 900);
  const float mid_surface = design.compartments[size_t(mid)].floor + boat.level(mid);
  const float aft_surface = design.compartments[size_t(aft)].floor + boat.level(aft);
  require(boat.level(aft) == 0 && mid_surface > frame.sill() + .2f && boat.door_flow(door) == 0,
          "the closed plain door let water through, or the middle section stayed below the sill");
  constexpr float rho_g = 1000 * gravity_acceleration;
  const float gauge = boat.door_difference(door);
  require(std::abs(gauge + rho_g * (mid_surface - frame.sill())) < .01f * rho_g * (mid_surface - frame.sill()),
          "the door manometer does not show the water above the sill on the far side");
  require(use(boat, door), "the aft door did not open against the water");
  advance(boat, 1);
  const float top = std::max(mid_surface, aft_surface);
  const float wet = std::clamp((top - frame.sill()) / (frame.lintel() - frame.sill()), 0.0f, 1.0f);
  const float middle = (frame.sill() + std::min(frame.lintel(), top)) / 2;
  const float head = std::max(0.0f, mid_surface - middle) - std::max(0.0f, aft_surface - middle);
  const float expected = design.discharge * frame.area() * wet * std::sqrt(2 * gravity_acceleration * head);
  require(std::abs(boat.door_flow(door) - expected) < .001f * expected, "the open door does not follow the orifice law");
  require(std::ranges::any_of(boat.jets(), [&](const jet& stream) {
            return !stream.spray && stream.axis.GetZ() < -.99f && std::abs(stream.mouth.GetZ() - frame.centre.GetZ()) < .01f; }),
          "the open door has no jet into the aft section");
  advance(boat, 60);
  require(boat.level(aft) > 0, "the open door did not pass water into the aft section");
}

// На 100 м машинное, залитое через пробоину, стоит под давлением глубины. Манометр двери это
// показывает; открытая дверь выпускает воду по закону отверстия, а человек без костюма выходит из строя.
void coastal_pressure(const boat_layout& shallow) {
  auto design = shallow;
  design.depth = 100;
  constexpr float rho_g = 1000 * gravity_acceleration;
  const auto engine = design.region_index("engine");
  const auto electrical = design.region_index("electrical");
  const auto berths = design.region_index("berths");
  const auto hatch = design.passage_index("engine_door");
  const auto bay_door = design.passage_index("electrics_door");
  const Vec3 hit(breach_x, breach_y, breach_z);
  for (const bool suited : {true, false}) {
    lab boat(design);
    if (suited) boat.wear(0);
    seal(boat);
    walk_to(boat, 2, -7.05f);
    require(use(boat, bay_door) && !boat.opened(bay_door), "the electrical bay door did not close");
    boat.strike(hit, breach_radius);
    advance(boat, 1);
    advance_until(boat, 3000, [&] { return std::ranges::none_of(boat.jets(), [](const jet& j) { return !j.spray; }); },
                  "the deep engine bay never filled");
    require(std::abs(boat.head(engine) - design.surface()) < .01f &&
            std::abs(boat.pressure(engine, 0) - rho_g * design.surface()) < 1e-3f * rho_g * design.surface(),
            "the flooded engine open to the sea is not at the pressure of the depth");
    require(boat.level(electrical) == 0 && std::abs(boat.door_difference(hatch) + boat.pressure(engine, 0)) < 1e-3f * boat.pressure(engine, 0),
            "the closed hatch leaked or its manometer missed the difference");
    require(use(boat, hatch), "the crew could not open the hatch against the pressure");
    advance(boat, 1);
    require(boat.knocked_down() && boat.jet_force() > design.knockdown, "the rush through the opened hatch did not knock the crew down");
    if (suited) {
      const auto rush = std::ranges::find_if(boat.jets(), [](const jet& stream) { return !stream.spray && stream.axis.GetZ() > .99f; });
      std::cout << std::format("Knockdown | hatch at 100 m: {:.0f} N at {:.2f} m from the opening, rush {:.1f} m³/s at {:.1f} m/s, "
                               "momentum {:.0f} kN, engine head {:.1f} m below the surface\n", boat.jet_force(),
                               boat.feet().GetZ() - design.passages[size_t(hatch)].centre.GetZ(), std::abs(boat.door_flow(hatch)),
                               rush->speed, rush->momentum() / 1000, design.surface() - boat.head(engine));
    }
    // Вода идёт через пробоину и люк последовательно: расход ограничен меньшим отверстием,
    // а давление в машинном сразу падает до того, что держит пробоина.
    const auto through = std::ranges::find_if(boat.leaks(), [](const hull_leak& entry) { return !entry.crack; });
    require(through != boat.leaks().end() && boat.door_flow(hatch) > 5 &&
            std::abs(boat.door_flow(hatch) - through->flow) < .02f * through->flow &&
            boat.head(engine) < design.surface() - 50 && std::ranges::any_of(boat.jets(), [](const jet& stream) {
              return !stream.spray && stream.axis.GetZ() > .99f; }),
            "the open hatch did not pass the breach inflow as a jet into the electrical bay");
    advance(boat, 400);
    require(std::abs(boat.head(electrical) - design.surface()) < .01f && std::abs(boat.door_difference(hatch)) < 1000,
            "the electrical bay did not come to the depth pressure through the open hatch");
    require(boat.level(berths) == 0 && boat.door_difference(bay_door) < -.9f * boat.pressure(electrical, 0),
            "the closed plain door did not hold the pressurised bay");
    require(boat.incapacitated() != suited, suited ? "the diving suit did not protect against 10 bar"
                                                   : "a crew member without a suit survived 10 bar");
    // Выведенный из строя лежит куклой и не встаёт.
    if (!suited) {
      advance(boat, 600);
      require(boat.ragdoll(), "the crew member disabled by pressure got up");
    }
  }

  // Шлюз на глубине: заполненная камера без выхода не под давлением; открытый люк уравнивает
  // давление без потока, потому что камера уже полна.
  lab lock(design);
  lock.wear(0);
  const auto chamber = design.region_index("wet");
  const auto outer = design.passage_index("wet_outer");
  const auto& room = design.compartments[size_t(chamber)];
  require(operate(lock, device::dive_cycle), "the wet lock did not start filling at depth");
  advance_until(lock, 3000, [&] { return lock.level(chamber) > room.top - room.floor - .01f; }, "the wet lock did not fill");
  advance(lock, 2);
  require(std::abs(lock.head(chamber) - room.top) < .01f, "a sealed full chamber was pressurised");
  require(use(lock, outer), "the filled lock did not open its outer hatch at depth");
  advance(lock, 2);
  require(std::abs(lock.head(chamber) - design.surface()) < .01f && std::abs(lock.door_flow(outer)) < 1e-3f,
          "opening the full lock to the sea did not equalise without flow");
}

// Круглый корпус: пробоина на изогнутом днище под настилом, сварка сверху сквозь настил.
void round_hull(const boat_layout& design) {
  verify_layout(design);
  const auto& grid = design.plating;
  const auto mid = design.region_index("mid");
  const auto fore = design.region_index("fore");
  require(grid.size() > 8000 && design.compartments.size() == 3, "round hull is not covered by plating cells");
  lab boat(design);
  const auto holes = damaged(boat, true);
  std::vector<uint32_t> strips;
  for (const auto cell : holes) {
    strips.push_back(grid.place(cell).strip);
  }
  std::ranges::sort(strips);
  strips.erase(std::unique(strips.begin(), strips.end()), strips.end());
  const auto open = std::ranges::count_if(boat.leaks(), [](const hull_leak& entry) { return !entry.crack; });
  require(open == 1 && strips.size() > 1 && std::ranges::all_of(holes, [&](const tile t) {
            return grid.strip(t).inner == mid && grid.centre(t).GetY() < 0; }),
          "the bottom breach is not one holed cluster across several curved facets under the decking");
  const auto& leak = *std::ranges::find_if(boat.leaks(), [](const hull_leak& entry) { return !entry.crack; });
  require(leak.normal.GetY() < -.9f, "the bottom breach does not face down");
  // Трещина носовой секции заварена: туда воде остаётся только закрытый люк.
  for (const auto cell : damaged(boat)) {
    if (grid.strip(cell).inner == fore) require(boat.operated(plate(cell), action::repair), "could not weld the fore crack");
  }
  advance(boat, 200);
  require(boat.level(mid) > 0 && boat.level(fore) == 0, "the bottom breach did not flood only the middle section");
  require(std::ranges::any_of(boat.jets(), [](const jet& stream) { return !stream.spray && stream.axis.GetY() > .9f; }),
          "the bottom breach has no upward jet");

  // Струя днища проходит решётку настила: над пробоиной встают, когда первичный напор кончился.
  lab dry(design);
  advance(dry, int(design.handling.surge_s / tick_seconds) + 1);
  walk_to(dry, 2, .3f, true);
  require(dry.location() == mid, "the crew did not reach the middle section");
  for (const auto cell : holes) {
    require(visible(dry, plate(cell), grid.centre(cell)), "a bottom cell is out of reach through the decking");
  }
  require(weld_all(dry) == 0 && dry.leaks().empty(), "welding through the decking did not seal the round hull");
  advance(dry, 60);
  require(dry.jets().empty(), "the welded round hull still leaked");
  require(std::ranges::all_of(std::views::iota(size_t(0), design.panels.size()), [&](const size_t i) {
            return dry.panel(i) == panel_state::laid; }), "the shallow bottom breach tore the decking");
}

// Настил круглого корпуса: насос под правой половиной виден только после того, как её поднимут;
// стоя на секции, её не поднять; рядом с поднятой проходят; струя глубины срывает лист.
void round_decking(const boat_layout& design) {
  const auto pump_box = [&](const lab& simulation) { return simulation.device_marker(device::pump); };
  const auto panel_over = [&](const Vec3 point) {
    for (size_t i = 0; i < design.panels.size(); ++i) {
      if (design.panels[i].covers(point)) return i;
    }
    require(false, "no decking panel over the point");
    return size_t(0);
  };
  lab boat(design);
  seal(boat);
  const auto pump = pump_box(boat).centre;
  const auto above = panel_over(Vec3(pump.GetX(), 0, pump.GetZ()));
  const target pump_target{target_kind::device, uint8_t(device::pump)};
  const target lid{target_kind::panel, uint32_t(above)};
  walk_to(boat, 2, pump.GetZ() + .1f, true);
  walk_to(boat, 0, -.6f, true);
  require(!visible(boat, pump_target, pump) && visible(boat, lid, Vec3(pump.GetX(), 0, pump.GetZ())),
          "the pump under the decking is in reach before the panel is raised");
  require(boat.operated(lid, action::use) && boat.panel(above) == panel_state::raised, "the crew could not raise the decking panel");
  require(visible(boat, pump_target, pump) && boat.operated(pump_target, action::use) && !boat.running(device::pump),
          "the raised panel did not open the way to the pump");
  require(boat.operated(pump_target, action::use) && boat.running(device::pump), "the pump did not restart");
  // Мимо поднятой секции по левой половине: от носового края её полосы до кормового (за ним батарея).
  float z_min = 1e9f, z_max = -1e9f;
  for (const auto p : design.panels[above].contour) {
    z_min = std::min(z_min, p.GetZ());
    z_max = std::max(z_max, p.GetZ());
  }
  // Из трюма под поднятым листом выходят шагом: кромка настила 0,42 м ниже шага 0,45.
  {
    lab pit(design);
    seal(pit);
    walk_to(pit, 2, pump.GetZ() + .1f, true);
    walk_to(pit, 0, -.6f, true);
    require(pit.operated(lid, action::use), "the crew could not raise the panel over the bilge");
    const float spot = pump.GetZ() > (z_min + z_max) / 2 ? z_min + .3f : z_max - .3f;
    walk_to(pit, 2, spot);
    advance(pit, 60, Vec3::sAxisX());
    const float bilge = pit.feet().GetY();
    require(bilge < -.25f, "the crew did not step down into the bilge under the raised panel");
    const auto start = pit.tick();
    advance_until(pit, 120, [&] { return pit.grounded() && pit.feet().GetY() > -.05f; },
                  "the crew could not step out of the bilge onto the decking", -Vec3::sAxisX());
    std::cout << std::format("Step | out of the bilge {:.2f} m below the decking in {:.2f} s\n", -bilge,
                             float(pit.tick() - start) * tick_seconds);
  }
  walk_to(boat, 2, z_max + .4f);
  walk_to(boat, 2, z_min + .35f);
  require(boat.location() == design.region_index("aft"), "the crew could not pass beside the raised panel");
  walk_to(boat, 2, pump.GetZ() + .1f, true);
  require(boat.operated(lid, action::use) && boat.panel(above) == panel_state::laid, "the decking panel did not go back down");
  walk_to(boat, 0, .6f);
  require(!boat.operated(lid, action::use) && boat.panel(above) == panel_state::laid, "the panel lifted under the crew standing on it");

  // На 100 м струя пробоины днища срывает листы над ней.
  auto deep_design = design;
  deep_design.depth = 100;
  lab deep(deep_design);
  const auto& leak = *std::ranges::find_if(deep.leaks(), [](const hull_leak& entry) { return !entry.crack; });
  const auto above_jet = Vec3(leak.centre.GetX(), 0, leak.centre.GetZ());
  advance(deep, 2);
  // Струя по оси днища бьёт в шов между половинами и срывает обе; другие листы держатся.
  std::vector<size_t> torn;
  for (size_t i = 0; i < design.panels.size(); ++i) {
    if (deep.panel(i) == panel_state::torn) torn.push_back(i);
  }
  require(!torn.empty() && std::ranges::all_of(torn, [&](const size_t i) {
            const auto& near = design.panels[i];
            return near.covers(above_jet + Vec3(.05f, 0, 0)) || near.covers(above_jet - Vec3(.05f, 0, 0)); }),
          "the deep bottom jet did not tear exactly the decking above it");
  // Пробоину заваривают, затем лист кладут обратно.
  require(weld_all(deep) == 0, "the deep bottom breach could not be welded");
  advance(deep, 2);
  for (const auto i : torn) {
    require(deep.operated({target_kind::panel, uint32_t(i)}, action::use) && deep.panel(i) == panel_state::laid,
            "a torn panel could not be laid back");
  }
}

// Фазы воды на человеке: первичный напор сбивает, затем управление возвращается. Числа печатаются:
// это и есть время, через которое игрок попадает в залитый отсек при данных ручках `crew.water`.
void water_phases(const boat_layout& coastal, const boat_layout& round) {
  const auto& handling = coastal.handling;
  // Кукла на сухой палубе встаёт сама; лёжа ничего не делает.
  {
    lab boat(coastal);
    advance(boat, 10);
    boat.step({.fall = true});
    require(boat.ragdoll() && boat.doll().size() == 11 && !use(boat, coastal.passage_index("engine_door")),
            "a fallen crew member is not an 11-limb ragdoll or still works");
    const auto fell = boat.tick();
    advance_until(boat, int(4 / tick_seconds), [&] { return !boat.knocked_down(); }, "the ragdoll did not stand up on the dry deck");
    require(boat.grounded() && !boat.crouched(), "the ragdoll did not stand up on its feet");
    std::cout << std::format("Ragdoll | dry deck: standing again {:.2f} s after the fall\n", float(boat.tick() - fell) * tick_seconds);
  }
  // Люк в заливаемое машинное: напор сбивает и уносит, потом руками за проём — внутрь.
  {
    lab boat(coastal);
    const auto engine = coastal.region_index("engine");
    advance(boat, 310);
    walk_to(boat, 2, -7.05f);
    walk_to(boat, 0, -.36f);
    const auto hatch = coastal.passage_index("engine_door");
    require(use(boat, hatch), "crew could not open the engine bulkhead for the surge probe");
    const auto opened = boat.tick();
    bool fell = false;
    const float budget = handling.surge_s + 1 + 4 / handling.grip_mps + 3;
    advance_until(boat, int(budget / tick_seconds), [&] {
      fell = fell || boat.knocked_down();
      return boat.location() == engine;
    }, "after the surge the crew could not get into the flooding engine bay", -Vec3::sAxisZ());
    require(fell, "the surge from the opened hatch did not knock the crew down");
    std::cout << std::format("Water phases | into the flooding engine {:.1f} s after opening the hatch (surge {:.1f} s, grip {:.2f} m/s)\n",
                             float(boat.tick() - opened) * tick_seconds, handling.surge_s, handling.grip_mps);
  }
  // Струя снизу на глубине подбрасывает; после напора человек снова управляет собой и уходит вбок.
  {
    auto deep = round;
    deep.depth = 100;
    lab boat(deep);
    seal(boat);
    walk_to(boat, 2, .3f);
    walk_to(boat, 0, 0);
    boat.strike({0, -.85f, .3f}, .3f);
    advance_until(boat, 60, [&] { return boat.knocked_down(); }, "the jet from below did not knock the crew down");
    // Кукла висит под напором у потолка, потом опускается в воде и встаёт: напор + 2,5 с.
    advance_until(boat, int((deep.handling.surge_s + 2.5f) / tick_seconds), [&] { return !boat.knocked_down(); },
                  "the crew did not regain control after the surge from below");
    const auto before = boat.feet();
    advance(boat, int(2 / tick_seconds), Vec3::sAxisX());
    require(boat.feet().GetX() > before.GetX() + .5f, "the settled jet from below still pins the crew");
  }
  // Вся лодка залита, насос кормы гонит воду через дверь — вплавь в соседний отсек всё равно можно.
  {
    lab boat(round);
    const auto aft = round.region_index("aft");
    const auto mid = round.region_index("mid");
    require(boat.running(device::pump) && boat.opened(round.passage_index("aft_door")), "the aft pump or door is not ready");
    boat.strike({0, -.85f, .3f}, .6f);
    const auto full = [&](const region r) { return boat.level(r) > .95f * (round.compartments[size_t(r)].top - round.compartments[size_t(r)].floor); };
    advance_until(boat, 6000, [&] { return full(aft) && full(mid); }, "the round boat did not flood");
    require(boat.door_flow(round.passage_index("aft_door")) != 0, "no flow through the door of the flooded boat");
    const auto start = boat.tick();
    advance_until(boat, int(8 / tick_seconds), [&] { return boat.location() == mid; },
                  "the swimmer could not cross the door between flooded sections", Vec3::sAxisZ());
    require(boat.swimming(), "the crew did not swim in the flooded boat");
    std::cout << std::format("Water phases | swim aft to mid in the flooded boat {:.1f} s, door flow {:.2f} m³/s\n",
                             float(boat.tick() - start) * tick_seconds, std::abs(boat.door_flow(round.passage_index("aft_door"))));
    // Кукла в залитом отсеке всплывает пловцом.
    const auto fell = boat.tick();
    boat.step({.fall = true});
    require(boat.ragdoll(), "the swimmer did not fall as a ragdoll");
    advance_until(boat, int(6 / tick_seconds), [&] { return !boat.knocked_down(); }, "the ragdoll in the flooded boat did not recover");
    advance(boat, 30, Vec3::sAxisZ());
    require(boat.swimming(), "the ragdoll in the flooded boat did not recover as a swimmer");
    std::cout << std::format("Ragdoll | fell in the flooded boat, swimming again in {:.2f} s\n", float(boat.tick() - fell) * tick_seconds);
  }
  // По грудь в воде человек идёт по дну, а не плывёт, и идёт медленно.
  {
    lab boat(round);
    const auto mid = round.region_index("mid");
    const auto door = round.passage_index("aft_door");
    require(operate(boat, device::pump) && !boat.running(device::pump), "the aft pump did not stop for the wading probe");
    walk_to(boat, 2, -.6f);
    walk_to(boat, 0, -.6f);
    require(boat.location() == mid && use(boat, door) && !boat.opened(door), "the crew did not close themselves in the middle section");
    const float floor = round.compartments[size_t(mid)].floor;
    advance_until(boat, 6000, [&] { return floor + boat.level(mid) > 1.1f; }, "the middle section did not fill chest deep");
    const float start = boat.feet().GetZ();
    advance(boat, 30, Vec3::sAxisZ());
    const float pace = (boat.feet().GetZ() - start) / (30 * tick_seconds);
    require(!boat.swimming() && boat.grounded() && pace > .3f && pace < 1.5f, "chest deep water did not slow the wading crew");
    std::cout << std::format("Water phases | wading at {:.2f} m of water over the decking: {:.2f} m/s\n", floor + boat.level(mid), pace);
    // Упав по грудь в воде, человек встаёт на дно, а не всплывает пловцом.
    const auto fell = boat.tick();
    boat.step({.fall = true});
    require(boat.ragdoll() && !boat.doll().empty(), "the crew did not fall as a ragdoll in chest deep water");
    advance_until(boat, int(6 / tick_seconds), [&] { return !boat.knocked_down(); }, "the ragdoll did not stand up in chest deep water");
    require(!boat.swimming() && boat.grounded() && boat.doll().empty(), "the ragdoll in chest deep water did not stand on the bottom");
    std::cout << std::format("Ragdoll | fell in {:.2f} m of water, standing again in {:.2f} s\n", floor + boat.level(mid),
                             float(boat.tick() - fell) * tick_seconds);
  }
  // Шлюз сливается: пловец встаёт, как только вода ниже `neck_m − 0.15` над полом, не дожидаясь пола.
  {
    lab lock(coastal);
    seal(lock);
    walk_to(lock, 2, 0);
    const auto inner = coastal.passage_index("wet_inner");
    const auto wet = coastal.region_index("wet");
    require(use(lock, inner), "coastal inner lock hatch did not open");
    walk_to(lock, 0, 1.43f);
    require(use(lock, inner) && operate(lock, device::dive_cycle), "coastal wet lock did not start filling");
    advance(lock, 240);
    advance(lock, 30, Vec3::sAxisZ());
    advance(lock, 30, -Vec3::sAxisZ());
    require(lock.swimming(), "the crew did not swim in the filled lock");
    require(operate(lock, device::dive_cycle), "coastal wet lock did not start draining");
    advance_until(lock, 600, [&] { return !lock.swimming(); }, "the swimmer did not stand up in the draining lock");
    // Пол шлюза — палуба на нуле, дно объёма ниже неё.
    const float over_deck = coastal.compartments[size_t(wet)].floor + lock.level(wet);
    require(over_deck > coastal.handling.neck_m - .2f, "the swimmer stood up well below the neck threshold");
    std::cout << std::format("Water phases | stood up in the draining lock at {:.2f} m of water over the deck\n", over_deck);
  }
}

// Трудная модель для требований к GLB: купола, рубка с рождением углов, отсек из двух выпуклых частей,
// выносные части. Импорт уже проверил покрытие и швы; здесь — что рубка стала частью отсека.
void sail_hull(const boat_layout& design) {
  verify_layout(design);
  const auto& grid = design.plating;
  const auto mid = design.region_index("mid");
  // Плоский верх корпуса между вершинами 14 и 18 32-угольника радиусом 1,6 м с центром на 0,75.
  const float angle = std::numbers::pi_v<float> * 3 / 8;
  const float edge = 1.6f * std::cos(angle), flat = .75f + 1.6f * std::sin(angle), roof = 3.6f;
  require(design.appendages.size() == 3 && std::ranges::all_of(design.appendages, [](const appendage& part) {
            return part.collision && !part.faces.empty(); }) && design.appendages[2].paint == 0x8a7a52,
          "the rudder, fins and screw are not loaded as colliding appendages");
  float sail_area = 0, roof_area = 0;
  for (size_t i = 0; i < grid.size(); ++i) {
    const auto cell = tile(i);
    if (grid.centre(cell).GetY() < flat + .01f) continue;
    require(grid.strip(cell).inner == mid && grid.strip(cell).outer == region::outside, "a sail cell is not plating of the middle section");
    sail_area += grid.area(cell);
    if (grid.outward(cell).GetY() > .99f) roof_area += grid.area(cell);
  }
  // Крыша 1,22 × 2,1 м, борта — трапеции 3,2 и 2,1 м по низу и верху, покатые стенки с подъёмом 0,5 и 0,6 м.
  const float rise = roof - flat, width = 2 * edge;
  const float expected = width * 2.1f + 2 * rise * (3.2f + 2.1f) / 2 +
                         width * (std::hypot(.5f, rise) + std::hypot(.6f, rise));
  require(std::abs(sail_area - expected) < .01f * expected && std::abs(roof_area - width * 2.1f) < .01f,
          "the sail is not covered by plating cells edge to edge");
  // Рубка — верхняя часть отсека: над плоским верхом корпуса воды помещается ровно объём рубки.
  const auto& room = design.compartments[size_t(mid)];
  const float base = flat - room.floor, top = roof - room.floor;
  const float sail_volume = width * rise * (3.2f + 2.1f) / 2;
  require(std::abs(room.volume_at(top) - room.volume_at(base) - sail_volume) < .01f * sail_volume &&
          std::abs(room.mesh->capacity - room.volume_at(top)) < .001f * room.mesh->capacity,
          "the sail part does not add its volume on top of the middle section");
  lab boat(design);
  // Кормовая дверь закрыта: середина заливается одна, снизу, и рубка заполняется последней.
  advance_until(boat, 6000, [&] { return boat.level(mid) > base + .3f; }, "water from the bottom breach did not rise into the sail");
  std::cout << std::format("Sail hull | sail plating {:.2f} m² (expected {:.2f}), roof {:.2f} m², sail volume {:.2f} m³, "
                           "water in the sail after {} ticks\n", sail_area, expected, roof_area,
                           room.volume_at(top) - room.volume_at(base), boat.tick());

  // Настил — решётка: струя днища проходит его. Над пробоиной напор сбивает и подбрасывает куклу;
  // после напора стоящего поток не поднимает и не держит.
  {
    lab grate(design);
    advance(grate, 2);
    require(std::ranges::any_of(grate.jets(), [](const jet& stream) {
              return !stream.spray && stream.axis.GetY() > .9f && stream.mouth.GetY() + stream.length > .5f; }),
            "the bottom jet stopped at the decking grating");
    const auto door = design.passage_index("aft_door");
    advance(grate, int(design.handling.surge_s / tick_seconds));
    require(use(grate, door), "the aft door of the sail hull did not open");
    walk_to(grate, 2, .3f);
    walk_to(grate, 0, 0);
    require(!grate.knocked_down() && grate.grounded(), "the settled bottom jet lifted the crew standing over it");
    advance(grate, 60);
    require(!grate.knocked_down() && grate.grounded() && grate.feet().GetY() < .05f,
            "the settled bottom jet held the crew standing over it");
    // Новая пробоина прямо под ногами: первичный напор.
    grate.strike({0, -.85f, .3f}, .3f);
    float peak = -1e9f;
    advance_until(grate, 30, [&] { return grate.ragdoll(); }, "the surge from below did not knock down the crew standing over it");
    const auto knocked = grate.tick();
    advance_until(grate, int((design.handling.surge_s + 2.5f) / tick_seconds), [&] {
      for (const auto& limb : grate.doll()) peak = std::max(peak, limb.centre.GetY());
      return !grate.knocked_down(); }, "the crew did not get up after the surge from below");
    // Вода трюма над пробоиной гасит затопленную струю: куклу подбрасывает, но не к потолку
    // рубки (3,6 м), как было бы без воды.
    require(peak > .5f && peak < 2.5f, "the water over the hole did not fade the surge from below");
    std::cout << std::format("Sail hull | surge from below through the grating: ragdoll up to {:.2f} m, control back in {:.2f} s\n",
                             peak, float(grate.tick() - knocked) * tick_seconds);
  }
}
}
}

namespace devils_engine::phy05 {
namespace {
// Прыжок под высоким потолком катера поднимает ноги выше 0,6 м: хватает на уступ выше шага.
void jump_height(const boat_layout& design) {
  lab crew(design);
  advance(crew, 30);
  require(crew.grounded(), "the crew did not stand at the coastal spawn");
  const float floor = crew.feet().GetY();
  float apex = floor;
  crew.step({Vec3::sZero(), false, false, true});
  for (int i = 0; i < 60; ++i) {
    crew.step({});
    apex = std::max(apex, crew.feet().GetY());
  }
  require(apex - floor > .6f && crew.grounded(), "a jump did not lift the feet above 0.6 m");
  std::cout << std::format("Jump | feet up to {:.2f} m\n", apex - floor);
}

// Верхняя рубка: объём над плоским верхом корпуса — часть среднего отсека; на навесную
// платформу поднимаются по лестнице из колодца у кормовой стенки и стоят под скошенным потолком.
void tower_hull(const boat_layout& design) {
  verify_layout(design);
  const auto mid = design.region_index("mid");
  const auto& room = design.compartments[size_t(mid)];
  // Сечение рубки вдоль лодки — четырёхугольник от плоского верха до скошенного потолка.
  constexpr float flat = 2.2467f, width = 2.0f;
  const std::array<std::pair<float, float>, 4> outline{{{-1.8f, flat}, {-1.5f, 4.6f}, {1.3f, 4.3f}, {2.0f, flat}}};
  float area = 0;
  for (size_t i = 0; i < outline.size(); ++i) {
    const auto [z0, y0] = outline[i];
    const auto [z1, y1] = outline[(i + 1) % outline.size()];
    area += z1 * y0 - z0 * y1;
  }
  const float expected = area / 2 * width;
  const float above = room.mesh->capacity - room.volume_at(flat - room.floor);
  require(std::abs(above - expected) < .01f * expected, "the tower volume above the flat top is not the declared prism");
  require(design.locate({0, 3.6f, 0}) == mid && design.locate({0, 3.6f, -3.0f}) != mid,
          "the tower is not a part of the middle section");
  const auto platform = std::ranges::count_if(design.panels, [](const deck_panel& sheet) { return sheet.deck == 1; });
  require(platform == 4, "the tower platform is not cut into four grating panels");

  lab crew(design);
  advance(crew, 10);
  walk_to(crew, 2, -1.15f);
  require(crew.on_ladder() && crew.feet().GetY() < .05f, "the tower ladder is not reachable from the decking");
  const auto start = crew.tick();
  walk_to(crew, 1, 2.6f);
  walk_to(crew, 2, -.3f);
  advance(crew, 30);
  require(!crew.on_ladder() && crew.grounded() && std::abs(crew.feet().GetY() - 2.4f) < .08f && crew.location() == mid,
          "did not step from the ladder onto the tower platform");
  const float climb = float(crew.tick() - start) * tick_seconds;
  // К носу потолок опускается; до z 1.1 над платформой ещё стоят во весь рост.
  walk_to(crew, 2, 1.1f);
  require(!crew.crouched() && crew.grounded(), "the crew could not stand under the sloped tower roof");
  walk_to(crew, 2, -.3f);
  walk_to(crew, 2, -1.15f);
  require(crew.on_ladder(), "could not get back onto the tower ladder");
  walk_to(crew, 1, .05f);
  walk_to(crew, 2, 0);
  advance(crew, 30);
  require(crew.grounded() && crew.feet().GetY() < .05f && crew.location() == mid, "the ladder did not bring the crew back to the decking");
  std::cout << std::format("Tower hull | tower {:.2f} m³ above the flat top ({:.2f} expected), ladder to the platform at 2.40 m in {:.2f} s\n",
                           above, expected, climb);

  // Зажатый подъём на полу после прыжка не держит в воздухе: руки тянут по ходу только в
  // воде и на лестнице.
  lab hover(design);
  advance(hover, 30);
  hover.step({Vec3::sAxisY(), false, false, true});
  advance(hover, 90, Vec3::sAxisY());
  require(hover.grounded() && hover.feet().GetY() < .05f, "holding rise after a jump kept the crew in the air");

  // Мелкий предмет проплывает мимо человека: капсула его не толкает и на него не наступает.
  lab passing(design);
  advance(passing, 60);
  require(passing.item().has_value(), "the tower hull lost its loose item");
  const auto resting = passing.item()->centre;
  walk_to(passing, 0, resting.GetX());
  float highest = passing.feet().GetY();
  for (int i = 0; i < 1000 && passing.feet().GetZ() < resting.GetZ() + .8f; ++i) {
    passing.step({Vec3::sAxisZ(), false});
    highest = std::max(highest, passing.feet().GetY());
  }
  advance(passing, 10);
  const float moved = (passing.item()->centre - resting).Length();
  require(passing.feet().GetZ() >= resting.GetZ() + .8f && highest < .03f && moved < .03f,
          "the crew pushed or stepped on the small item instead of walking through it");
}

// Наружный кожух: где он есть, удар снаружи по обшивке слабее, а повторный по прорехе — в полную
// силу; целый кожух держит выход из пробоины, сварка изнутри восстанавливает его.
void tower_casing(const boat_layout& design) {
  require(design.casing.has_value(), "the tower hull has no outer casing");
  const auto& casing = *design.casing;
  const auto& grid = design.plating;
  // Кожух облегает всю лодку: перед каждой наружной ячейкой — грань, кроме середины кормового
  // торца напротив открытого конца под вал; зазор не меньше 4 см, обычно 5–8. Открытые рёбра
  // сетки — только у кормового конца.
  const float stern = design.imported_shell->min.GetZ();
  size_t outer = 0, uncovered = 0;
  std::vector<float> gaps;
  for (size_t i = 0; i < grid.size(); ++i) {
    const auto cell = tile(i);
    if (grid.strip(cell).outer != region::outside) continue;
    ++outer;
    const auto c = grid.centre(cell);
    if (casing.front[i] >= 0) {
      gaps.push_back(casing.clearance[i]);
      continue;
    }
    ++uncovered;
    require(c.GetZ() < stern + .01f && Vec3(c.GetX(), c.GetY() - .75f, 0).Length() < .2f,
            std::format("hull cell {} at ({:.2f}, {:.2f}, {:.2f}) has no casing in front", i, c.GetX(), c.GetY(), c.GetZ()));
  }
  std::ranges::sort(gaps);
  const float median = gaps[gaps.size() / 2];
  require(casing.nodes.size() == 3 && casing.faces.size() > 8192 && gaps.front() >= .04f && median <= .07f,
          "the casing does not wrap the whole boat at a small gap");
  for (size_t i = 0; i < casing.faces.size(); ++i) {
    for (size_t c = 0; c < 3; ++c) {
      if (casing.next[i][c] >= 0) continue;
      const auto& f = casing.faces[i];
      require(std::min(f[c].GetZ(), f[(c + 1) % 3].GetZ()) < stern,
              "the casing has an open edge away from the stern opening");
    }
  }
  std::vector<uint8_t> backed(casing.faces.size());
  for (const auto face : casing.front) {
    if (face >= 0) backed[size_t(face)] = 1;
  }

  // Ячейка днища у кормы: перед ней кожух.
  const Vec3 point{0, -1.05f, -3.5f};
  tile bottom{};
  float best = 1e9f;
  for (size_t i = 0; i < grid.size(); ++i) {
    const float distance = (grid.centre(tile(i)) - point).Length();
    if (casing.front[i] >= 0 && distance < best) {
      best = distance;
      bottom = tile(i);
    }
  }
  require(best < .1f, "no hull cell under the casing at the aft bottom");
  const auto at = grid.centre(bottom), out = grid.outward(bottom);

  // Без кожуха и под ним — один и тот же удар.
  auto bare_design = design;
  bare_design.casing.reset();
  lab bare(bare_design), cased(design);
  advance(bare, 5);
  advance(cased, 5);
  constexpr float radius = .4f;
  bare.strike(at, radius);
  cased.strike(at, radius);
  const size_t full = bare.open_cells(), shielded = cased.open_cells(), torn = cased.casing_torn();
  require(full > 0 && shielded < full / 2 && torn > 0, "the intact casing did not take its share of the hit");
  cased.strike(at, radius);
  require(cased.open_cells() == full, "a second hit through the torn casing did not reach the hull in full force");

  // Начальный удар TAVL — итог по обшивке: кожух над ним сорван, обшивка как без кожуха.
  auto hit_design = design;
  plating_hit initial;
  initial.at = at;
  initial.radius = radius;
  hit_design.hits.push_back(initial);
  lab built(hit_design);
  require(built.open_cells() == full && built.casing_torn() > 0, "the initial hit did not describe the hull damage under a torn casing");

  // Пробоина изнутри под целым кожухом: наружу не выйти, луч упирается в кожух.
  lab sealed(design);
  advance(sealed, 5);
  require(sealed.operated({target_kind::tile, uint32_t(bottom)}, action::damage) &&
          sealed.operated({target_kind::tile, uint32_t(bottom)}, action::damage) &&
          sealed.state(bottom) == plating::holed && sealed.casing_torn() == 0, "could not hole the hull from inside under the casing");
  const auto from = at - out * .1f, to = at + out * .6f;
  const auto stop = sealed.ray(from, to);
  require(stop && std::abs(*stop - .1f - casing.clearance[size_t(bottom)]) < .02f,
          "the intact casing does not close the way out of the hull hole");
  sealed.strike(at, .3f);
  const auto open = sealed.ray(from, to);
  require(!open, "the torn casing still blocks the way out of the hull hole");

  // Сварка изнутри: шов кладёт и кожух перед ячейкой, у целой ячейки под прорехой — только кожух.
  for (int pass = 0; pass < 64 && (cased.open_cells() > 0 || cased.casing_torn() > 0); ++pass) {
    bool any = false;
    for (size_t i = 0; i < grid.size(); ++i) {
      const auto cell = tile(i);
      const auto face = casing.front[i];
      if (cased.state(cell) == plating::holed || cased.state(cell) == plating::cracked || (face >= 0 && !cased.casing_intact(size_t(face))))
        any = cased.operated({target_kind::tile, uint32_t(i)}, action::repair) || any;
    }
    if (!any) break;
  }
  size_t left = 0;
  for (size_t i = 0; i < casing.faces.size(); ++i) {
    left += backed[i] && !cased.casing_intact(i);
  }
  require(cased.open_cells() == 0 && left == 0, "welding from inside did not restore the casing in front of the cells");
  std::cout << std::format("Casing | {} faces over {} of {} outer cells, gap {:.3f} min, {:.3f} median | hit r {:.1f} m: {} holed cells "
                           "bare, {} under the casing, {} torn faces; the way out closed at {:.2f} m; welding restored the backed "
                           "faces, {} unbacked left torn\n", casing.faces.size(), outer - uncovered, outer, gaps.front(), median, radius,
                           full, shielded, torn, *stop, cased.casing_torn());
}
}
}

int main(const int argc, const char* const* argv) {
  using namespace devils_engine::phy05;
  require(argc == 7, "expected alternate, gallery, coastal, round-hull, sail-hull and tower-hull TAVL fixture paths");
  const auto source = read_layout_source();
  const auto design = parse_layout(source, "layout/capsule");
  const auto small = parse_layout(read_layout_source(argv[1]), argv[1]);
  const auto imported_source = read_layout_source(argv[2]);
  const auto imported = parse_layout(imported_source, argv[2]);
  const auto coastal = parse_layout(read_layout_source(argv[3]), argv[3]);
  const auto round = parse_layout(read_layout_source(argv[4]), argv[4]);
  const auto sail = parse_layout(read_layout_source(argv[5]), argv[5]);
  const auto towered_source = read_layout_source(argv[6]);
  const auto towered = parse_layout(towered_source, argv[6]);
  const devils_engine::kinesis::runtime jolt;
  geometry(design);
  flood_and_power(design);
  lock_cycles(design);
  vertical_routes(design);
  different_layout(design, small);
  changed_document(source);
  rejects_missing_endpoint(source);
  imported_decks(imported);
  rejects_open_volume(imported_source, argv[2]);
  rejects(towered_source, argv[6], "paint = 0x3d5560, ", "", "paint", "a casing without paint");
  rejects(towered_source, argv[6], "file = \"tower_hull.glb\"", "file = \"../layout/tower_hull.glb\"",
          "must be a relative path inside the layout folder", "a GLB outside the layout folder");
  torch_spares_devices(design);
  coastal_boat(coastal);
  coastal_plating(coastal);
  coastal_breach(coastal);
  leak_keeps_age(coastal);
  coastal_items(coastal);
  coastal_cut(coastal);
  coastal_swimmer(coastal);
  coastal_pressure(coastal);
  round_hull(round);
  round_decking(round);
  round_patterns(round);
  round_doors(round);
  sail_hull(sail);
  tower_hull(towered);
  tower_casing(towered);
  jump_height(coastal);
  water_phases(coastal, round);
  std::cout << "PHY05 verified: layouts, decks, power and locks, hull plating, torch cuts, swimmers, decking, watertight doors, pressure, depth jets, knockdown, water phases, impact patterns, sail and domes, tower platform, outer casing, loose items and porthole damage\n";
}
