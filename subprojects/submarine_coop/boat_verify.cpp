// Contracts of the boat set from disk (boat_design.h): the shipped coastal set loads and passes the checks that need
// no physics; a missing set and a GLB outside the set's folder are refused with the file named. Its structure in the
// interior physics (boat_hull.h): the crew member settles on the floor at the spawn and crouches, every declared repair
// is in sight from its access point, the lock doors keep their interlock, and a cut plating cell welds back. Its water
// (boat_water.h): water poured between rooms is kept, a holed room under the sea fills to the sea's head while a shut
// door keeps its neighbour dry, and the dive lock fills and drains with its doors following the water.

#include "boat_design.h"
#include "boat_hull.h"
#include "boat_water.h"

#include <chrono>
#include <filesystem>
#include <format>
#include <functional>
#include <iostream>
#include <string>

#include <Jolt/Jolt.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/PhysicsSystem.h>

#include "devils_engine/kinesis/jolt/convert.h"
#include "devils_engine/kinesis/runtime.h"
#include "devils_engine/utils/error.h"
#include "devils_engine/utils/fileio.h"

namespace {

using devils_engine::utils::error;
namespace boat = submarine_coop::boat;

std::string critical_message(const std::function<void()>& action) {
  try {
    action();
  } catch (const devils_engine::utils::critical_error& failure) {
    return failure.what();
  }
  error{}("boat verify: the action did not stop with a critical error");
}

void expect_contains(const std::string& text, const std::string_view part, const std::string_view what) {
  if (text.find(part) == std::string::npos) error{}("boat verify: {} reported '{}', expected '{}'", what, text, part);
}

boat::boat_layout load_coastal() {
  return boat::load_boat(std::filesystem::path(SUBMARINE_BOATS) / "coastal/coastal_boat.tavl");
}

void verify_coastal(const boat::boat_layout& layout) {
  boat::check_layout(layout);
  if (layout.compartments.empty() || layout.passages.empty() || layout.decks.empty() || layout.plating.size() == 0)
    error{}("boat verify: '{}' came without rooms, openings, decks or plating", layout.name);
  std::cout << std::format("Coastal set: {} rooms, {} openings, {} decks, {} plating cells, {} repairs; openings and cells "
                           "touch the rooms they name\n",
                           layout.compartments.size(), layout.passages.size(), layout.decks.size(), layout.plating.size(),
                           layout.patches.size());
}

void verify_refusals() {
  const std::string source = (std::filesystem::path(SUBMARINE_BOATS) / "coastal/inline.tavl").generic_string();
  expect_contains(critical_message([&] { boat::load_boat(std::filesystem::path(SUBMARINE_BOATS) / "coastal/none.tavl"); }),
                  "none.tavl", "a missing set");
  const auto coastal = std::filesystem::path(SUBMARINE_BOATS) / "coastal/coastal_boat.tavl";
  auto text = [&] {
    const auto read = devils_engine::file_io::read_text(coastal.string());
    if (!read) error{}("boat verify: cannot read '{}'", coastal.generic_string());
    return *read;
  }();
  const auto replace = [&](const std::string_view from, const std::string_view to) {
    auto copy = text;
    const auto at = copy.find(from);
    if (at == std::string::npos) error{}("boat verify: '{}' is not in the coastal set", from);
    copy.replace(at, from.size(), to);
    return copy;
  };
  expect_contains(critical_message([&] { boat::parse_layout(replace("file = \"coastal_boat.glb\"", "file = \"../coastal_boat.glb\""), source); }),
                  "must be a relative path inside the layout folder", "a GLB outside the set's folder");
  // Разбор документа называет поле, но не файл (так у всех документов на bindings::from_lua).
  expect_contains(critical_message([&] { boat::parse_layout(replace("imported = {", "unknown_imported = {"), source); }),
                  "$.unknown_imported", "an unknown field of the set");
  std::cout << "Refusals: a missing set and a GLB outside the set's folder stop with the file named, an unknown field "
               "with the field named\n";
}

}

// The set's structure with one crew member, as the voyage will hold it (without the voyage's ECS world: the components
// are plain values here).
struct interior {
  const boat::boat_layout& layout;
  devils_engine::kinesis::world space;
  devils_engine::kinesis::step_context stepping{16 * 1024 * 1024};
  devils_engine::kinesis::body_registry registry;
  boat::hull_plating plating;
  boat::hull_casing casing;
  boat::hull_patches patches;
  boat::boat_openings openings;
  boat::deck_sheets sheets;
  boat::hull_view view{plating, casing, patches, openings, sheets};
  boat::hull_bodies hull;
  boat::crew_walker walker;
  devils_engine::kinesis::character actor;
  boat::crew_stance stance;
  const devils_engine::kinesis::character* crew[1]{};

  explicit interior(const boat::boat_layout& layout)
      : layout(layout), space(boat::interior_world(layout, "boat verify")),
        registry(space, {boat::structure_bodies(layout), boat::structure_bodies(layout)}),
        hull(layout, space, registry, view),
        actor(space, walker.character("boat verify crew", nullptr), devils_engine::kinesis::jolt::to_glm(layout.spawn),
              glm::quat::wxyz(1, 0, 0, 0), stepping) {
    crew[0] = &actor;
  }

  void step(const boat::walk_input& input) {
    walker.step(actor, stance, input, hull, {}, stepping, registry);
    space.step(stepping, boat::tick_seconds, 1);
  }

  boat::occupants around() const { return {crew, {}}; }
};

void verify_hull(const boat::boat_layout& layout) {
  interior boat_world(layout);
  auto& w = boat_world;
  size_t holed = 0;
  for (size_t i = 0; i < layout.plating.size(); ++i) holed += boat::cell_state(w.plating, boat::tile(i)) == boat::plating::holed;
  if (!layout.hits.empty() && holed == 0) error{}("boat verify '{}': the {} initial hits left no hole", layout.name, layout.hits.size());

  for (int tick = 0; tick < 60; ++tick) w.step({});
  const auto feet = boat::Vec3(w.actor->GetPosition());
  const auto spawn_room = layout.locate(layout.spawn);
  if (!w.actor.grounded() || layout.locate(feet) != spawn_room || std::abs(feet.GetY() - layout.spawn.GetY()) > .05f)
    error{}("boat verify '{}': the crew member did not settle on the floor of '{}' at the spawn: feet ({:.3f}, {:.3f}, "
            "{:.3f}), grounded {}", layout.name, layout.region_name(spawn_room), feet.GetX(), feet.GetY(), feet.GetZ(),
            w.actor.grounded());
  for (int tick = 0; tick < 20; ++tick) w.step({.crouch = true});
  if (!w.stance.low) error{}("boat verify '{}': the crew member could not crouch at the spawn", layout.name);
  for (int tick = 0; tick < 20; ++tick) w.step({});
  if (w.stance.low) error{}("boat verify '{}': the crew member could not stand up at the spawn", layout.name);

  // Каждый объявленный ремонт виден с места доступа стоя или присев.
  size_t sightlines = 0;
  const auto probe = [&](const boat::target expectation, const boat::Vec3 point, const std::optional<boat::repair_access>& access) {
    if (!access) return;
    for (const auto height : {boat::standing_eye, boat::crouching_eye}) {
      const auto eye = access->feet + boat::Vec3(0, height, 0);
      const auto to_target = point - eye;
      if (to_target.IsNearZero()) continue;
      const auto hit = w.hull.aim(w.view, eye, to_target.Normalized(), false);
      if (hit && hit->kind == expectation.kind && hit->index == expectation.index) {
        ++sightlines;
        return;
      }
    }
    error{}("boat verify '{}': repair '{}' is out of reach from its access point on deck '{}'", layout.name,
            layout.name_of(expectation), layout.decks[access->deck].name);
  };
  for (size_t i = 0; i < layout.patches.size(); ++i)
    probe({boat::target_kind::hull, uint32_t(i)}, layout.patches[i].panel.centre, layout.patches[i].access);
  for (size_t i = 0; i < layout.devices.size(); ++i) {
    if (const auto& item = layout.devices[i]) probe({boat::target_kind::device, uint32_t(i)}, item->model.centre, item->access);
  }

  // Створки: свободная закрывается и открывается обратно; дверь шлюза не открывается, пока открыта парная.
  size_t doors = 0;
  for (size_t i = 0; i < layout.passages.size(); ++i) {
    const auto& door = layout.passages[i];
    if (door.interlock || door.require_filled || door.require_dock) continue;
    const auto which = boat::passage(i);
    const bool was = w.openings.open[i];
    if (!w.hull.toggle_opening(w.view, which, w.around(), {}) || !w.hull.toggle_opening(w.view, which, w.around(), {}) ||
        bool(w.openings.open[i]) != was)
      error{}("boat verify '{}': opening '{}' did not turn and turn back", layout.name, door.id);
    ++doors;
  }
  if (const auto& lock = layout.wet_lock) {
    const auto inner = lock->inner, outer = lock->outer;
    if (w.openings.open[size_t(inner)] || w.openings.open[size_t(outer)])
      error{}("boat verify '{}': the dive lock starts with a door open", layout.name);
    if (!w.hull.toggle_opening(w.view, inner, w.around(), {}))
      error{}("boat verify '{}': the dry dive lock did not open its inner door", layout.name);
    if (w.hull.toggle_opening(w.view, outer, w.around(), {}))
      error{}("boat verify '{}': the dive lock opened its outer door past the open inner one", layout.name);
    if (!w.hull.toggle_opening(w.view, inner, w.around(), {}))
      error{}("boat verify '{}': the dive lock did not close its inner door", layout.name);
  }

  // Разрез одной ячейки (с поиском отпавшего куска) и шов обратно, по 64 ячейкам вразброс.
  const auto& grid = layout.plating;
  const size_t samples = std::min<size_t>(64, grid.size());
  const auto started = std::chrono::steady_clock::now();
  size_t welded = 0;
  for (size_t k = 0; k < samples; ++k) {
    const auto cell = boat::tile(k * grid.size() / samples);
    if (boat::cell_state(w.plating, cell) != boat::plating::intact) continue;
    if (!w.hull.cut(w.view, cell) || !w.hull.weld(w.view, cell, w.around()) ||
        boat::cell_state(w.plating, cell) != boat::plating::welded)
      error{}("boat verify '{}': could not cut and weld back hull cell {}", layout.name, uint32_t(cell));
    ++welded;
  }
  const double each = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count() /
                      double(std::max<size_t>(1, welded));
  const auto stats = w.hull.plating_collision();
  std::cout << std::format("Coastal hull: {} holed cells after the set's hits, spawn settles and crouches, {} repair "
                           "sightlines, {} openings turn, dive lock interlock holds; cut + weld {:.2f} ms a cell over {} "
                           "cells ({} plating bodies, {} triangles, {:.1f} KB)\n",
                           holed, sightlines, doors, each, welded, stats.bodies, stats.triangles, double(stats.bytes) / 1024);
}

void verify_water(const boat::boat_layout& layout) {
  interior boat_world(layout);
  auto& w = boat_world;
  boat::compartment_water water;
  boat::water_memory memory;
  boat::water_controls controls;
  const boat::water_view state{water, memory, controls};
  boat::water_model model(layout);
  model.start(state);
  const auto rooms = layout.compartments.size();
  const auto total = [&] {
    double sum = 0;
    for (const auto volume : water.volume) sum += volume;
    return sum;
  };
  const auto room_named = [&](const std::string_view id) { return size_t(layout.region_index(id)); };

  // Вода между отсеками не появляется и не пропадает: над лодкой нет моря, насос без питания.
  constexpr float dry_sea = -10.0f;
  // Наливается до 0,3 м над порогом двери прохода: у катера объём отсека уходит в трюм под настил.
  const auto poured_into = room_named("transit");
  const auto& passage_room = layout.compartments[poured_into];
  const float sill = layout.passages[size_t(layout.passage_index("aft_passage"))].sill();
  water.volume[poured_into] = passage_room.volume_at(sill + .3f - passage_room.floor);
  const double poured = total();
  float spread = 0;
  for (int tick = 0; tick < 600; ++tick) model.advance(w.view, state, w.hull, dry_sea, false);
  for (size_t i = 0; i < rooms; ++i) {
    if (i != poured_into) spread += water.volume[i];
  }
  if (std::abs(total() - poured) > 1e-4 * poured || spread <= 0)
    error{}("boat verify '{}': {:.3f} m³ poured into the central passage became {:.5f} m³ ({:.3f} m³ spread through open "
            "doors)", layout.name, poured, total(), spread);

  // Отсек с пробоиной под морем заливается до напора моря; закрытая дверь держит соседа сухим.
  model.start(state);
  constexpr float deep_sea = 60.0f;
  std::optional<size_t> holed_room;
  for (const auto& leak : [&] {
         model.advance(w.view, state, w.hull, deep_sea, false);
         return model.leaks();
       }()) {
    if (!leak.crack && size_t(leak.inner) < rooms && leak.outer == boat::region::outside) holed_room = size_t(leak.inner);
  }
  if (!holed_room) error{}("boat verify '{}': the set's hits left no hole between a room and the sea", layout.name);
  for (int tick = 0; tick < 1800; ++tick) model.advance(w.view, state, w.hull, deep_sea, false);
  const auto& flooded = layout.compartments[*holed_room];
  const float full = flooded.volume_at(flooded.top - flooded.floor);
  const float expected = boat::water_density * boat::gravity_acceleration * (deep_sea - flooded.floor);
  const float pressure = model.pressure(boat::region(*holed_room), flooded.floor);
  if (water.volume[*holed_room] < full - 1e-2f || std::abs(pressure - expected) > 1e-3f * expected)
    error{}("boat verify '{}': '{}' under {:.0f} m of sea holds {:.2f} of {:.2f} m³ at {:.0f} Pa on the floor, expected full at "
            "{:.0f} Pa", layout.name, flooded.id, deep_sea, water.volume[*holed_room], full, pressure, expected);
  size_t dry_behind = 0;
  for (size_t i = 0; i < layout.passages.size(); ++i) {
    const auto& door = layout.passages[i];
    if (w.openings.open[i]) continue;
    const auto other = size_t(door.a) == *holed_room ? door.b : size_t(door.b) == *holed_room ? door.a : boat::region::outside;
    if (other == boat::region::outside) continue;
    // Сосед за закрытой дверью сух, если вода не пришла к нему другим путём (через открытые двери от другой течи).
    if (model.level(other) > 0) error{}("boat verify '{}': '{}' behind the shut '{}' took water", layout.name,
                                        layout.region_name(other), door.id);
    ++dry_behind;
  }

  // Шлюз: наружная дверь — только залитому, внутренняя — только сухому и не заливаемому.
  std::string lock_note = "no dive lock";
  if (const auto& lock = layout.wet_lock) {
    model.start(state);
    model.advance(w.view, state, w.hull, deep_sea, false);
    const auto chamber = size_t(lock->chamber);
    if (w.hull.toggle_opening(w.view, lock->outer, w.around(), model.lock(controls, false)))
      error{}("boat verify '{}': the dry dive lock opened its outer door", layout.name);
    controls.fill = true;
    if (w.hull.toggle_opening(w.view, lock->inner, w.around(), model.lock(controls, false)))
      error{}("boat verify '{}': the dive lock opened its inner door while filling", layout.name);
    int ticks = 0;
    for (; ticks < 3600 && w.openings.open[size_t(lock->outer)] == 0; ++ticks) {
      model.advance(w.view, state, w.hull, deep_sea, false);
      w.hull.toggle_opening(w.view, lock->outer, w.around(), model.lock(controls, false));
    }
    const float filled_to = model.level(lock->chamber);
    if (!w.openings.open[size_t(lock->outer)] || filled_to < model.fill_goal(lock->chamber) - .05f)
      error{}("boat verify '{}': the filling dive lock did not open its outer door ({:.2f} m of water)", layout.name, filled_to);
    if (!w.hull.toggle_opening(w.view, lock->outer, w.around(), model.lock(controls, false)))
      error{}("boat verify '{}': the dive lock did not shut its outer door", layout.name);
    controls.fill = false;
    int drained = 0;
    for (; drained < 3600 && w.openings.open[size_t(lock->inner)] == 0; ++drained) {
      model.advance(w.view, state, w.hull, deep_sea, false);
      w.hull.toggle_opening(w.view, lock->inner, w.around(), model.lock(controls, false));
    }
    if (!w.openings.open[size_t(lock->inner)] || model.level(lock->chamber) > .05f)
      error{}("boat verify '{}': the draining dive lock did not open its inner door ({:.2f} m of water)", layout.name,
              model.level(lock->chamber));
    w.hull.toggle_opening(w.view, lock->inner, w.around(), model.lock(controls, false));
    lock_note = std::format("dive lock '{}' fills in {:.1f} s and drains in {:.1f} s, its doors follow the water",
                            layout.compartments[chamber].id, ticks * boat::tick_seconds, drained * boat::tick_seconds);
  }
  std::cout << std::format("Coastal water: {:.2f} m³ kept while spreading ({:.3f} m³ left the passage); '{}' fills to the sea's "
                           "head under {:.0f} m, {} shut doors keep their neighbours dry; {}\n",
                           poured, spread, flooded.id, deep_sea, dry_behind, lock_note);
}

int main() {
  const devils_engine::kinesis::runtime physics;
  const auto coastal = load_coastal();
  verify_coastal(coastal);
  verify_hull(coastal);
  verify_water(coastal);
  verify_refusals();
  return 0;
}
