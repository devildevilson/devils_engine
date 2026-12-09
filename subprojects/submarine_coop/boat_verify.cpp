// Contracts of the boat set from disk (boat_design.h): the shipped coastal set loads and passes the checks that need
// no physics; a missing set and a GLB outside the set's folder are refused with the file named. Its structure in the
// interior physics (boat_hull.h): the crew member settles on the floor at the spawn and crouches, every declared repair
// is in sight from its access point, the lock doors keep their interlock, and a cut plating cell welds back. Its water
// (boat_water.h): water poured between rooms is kept, a holed room under the sea fills to the sea's head while a shut
// door keeps its neighbour dry, and the dive lock fills and drains with its doors following the water. The dock lock's
// outer hatch opens only with the dock latched, past a shut inner hatch, and lets no sea in.

#include "boat_crew.h"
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
#include <Jolt/Physics/Ragdoll/Ragdoll.h>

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
  boat::compartment_water water;
  boat::water_memory memory;
  boat::water_controls controls;
  boat::water_view waters{water, memory, controls};
  boat::water_model model;
  boat::crew_walker walker;
  devils_engine::kinesis::character actor;
  JPH::Ref<JPH::Ragdoll> doll;
  boat::crew_stance stance;
  const devils_engine::kinesis::character* crew[1]{};
  uint64_t tick = 0;
  // Where the sea stands over the set while the water flows (`flowing`); below the floor the sea stays out.
  float sea = -10.0f;
  bool flowing = false;
  bool disabled = false;

  explicit interior(const boat::boat_layout& layout)
      : layout(layout), space(boat::interior_world(layout, "boat verify")),
        registry(space, {boat::structure_bodies(layout), boat::structure_bodies(layout)}),
        hull(layout, space, registry, view), model(layout),
        actor(space, walker.character("boat verify crew", nullptr), devils_engine::kinesis::jolt::to_glm(layout.spawn),
              glm::quat::wxyz(1, 0, 0, 0), stepping),
        doll(walker.make_doll(space.system())) {
    crew[0] = &actor;
    model.start(waters);
    model.advance(view, waters, hull, sea, false);
  }
  ~interior() {
    if (space.system().GetBodyInterface().IsAdded(doll->GetBodyID(0))) doll->RemoveFromPhysicsSystem();
  }
  interior(const interior&) = delete;
  interior& operator=(const interior&) = delete;

  boat::crew_walker::context context() { return {space, stepping, registry, hull, model, tick}; }

  void step(const boat::walk_input& input) {
    ++tick;
    if (flowing) model.advance(view, waters, hull, sea, false);
    walker.step(actor, *doll, stance, input, {}, disabled, context());
    space.step(stepping, boat::tick_seconds, 1);
    walker.settle(actor, *doll, stance, disabled, context());
  }

  boat::Vec3 feet() const { return boat::crew_walker::feet(space.system(), actor, *doll, stance); }
  bool lying() const { return stance.mode == boat::crew_mode::fallen; }

  boat::occupants around() const { return {crew, {}, boat::crew_walker::limbs(*doll, stance)}; }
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

  // Стыковочный шлюз: наружный люк не открывается без захвата дока даже при сухой камере; при захвате открывается, пока
  // закрыт внутренний, и держит внутренний закрытым.
  if (const auto& lock = layout.dock_lock) {
    const auto inner = lock->inner, outer = lock->outer;
    const boat::lock_conditions free{}, latched{.docked = true};
    if (w.openings.open[size_t(inner)] || w.openings.open[size_t(outer)])
      error{}("boat verify '{}': the dock lock starts with a hatch open", layout.name);
    if (w.hull.toggle_opening(w.view, outer, w.around(), free))
      error{}("boat verify '{}': the dock lock opened its outer hatch without the dock latched", layout.name);
    if (!w.hull.toggle_opening(w.view, outer, w.around(), latched))
      error{}("boat verify '{}': the latched dock lock did not open its outer hatch", layout.name);
    if (w.hull.toggle_opening(w.view, inner, w.around(), latched))
      error{}("boat verify '{}': the dock lock opened its inner hatch past the open outer one", layout.name);
    if (!w.hull.toggle_opening(w.view, outer, w.around(), latched) || !w.hull.toggle_opening(w.view, inner, w.around(), free) ||
        !w.hull.toggle_opening(w.view, inner, w.around(), free))
      error{}("boat verify '{}': the dock lock did not shut its outer hatch and turn its inner one", layout.name);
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

  // Удар снаружи профилем: точка в метре за обшивкой притягивается к ближайшей ячейке, и та становится дырой.
  std::string strike_note = "no impact profiles";
  if (!layout.profiles.empty()) {
    const auto count_holes = [&] {
      size_t count = 0;
      for (size_t i = 0; i < grid.size(); ++i) count += boat::cell_state(w.plating, boat::tile(i)) == boat::plating::holed;
      return count;
    };
    std::optional<boat::tile> target;
    for (size_t i = 0; i < grid.size() && !target; ++i) {
      if (boat::cell_state(w.plating, boat::tile(i)) == boat::plating::intact && grid.outward(boat::tile(i)).GetY() < -.9f)
        target = boat::tile(i);
    }
    if (!target) error{}("boat verify '{}': no intact cell of the bottom to strike", layout.name);
    const auto cell = *target;
    const auto before = count_holes();
    boat::plating_hit hit;
    hit.at = grid.centre(cell) + grid.outward(cell) * 1.0f;
    hit.profile = 0;
    hit.seed = 7;
    w.hull.strike(w.view, hit);
    const auto after = count_holes();
    if (boat::cell_state(w.plating, cell) != boat::plating::holed || after <= before)
      error{}("boat verify '{}': a blow a metre off bottom cell {} left it {} ({} holes before, {} after)", layout.name,
              uint32_t(cell), int(boat::cell_state(w.plating, cell)), before, after);
    strike_note = std::format("a '{}' blow off the bottom holes {} cells", layout.profiles[0].id, after - before);
  }
  const auto stats = w.hull.plating_collision();
  std::cout << std::format("Coastal hull: {} holed cells after the set's hits, spawn settles and crouches, {} repair "
                           "sightlines, {} openings turn, dive lock interlock holds; cut + weld {:.2f} ms a cell over {} "
                           "cells ({} plating bodies, {} triangles, {:.1f} KB); {}\n",
                           holed, sightlines, doors, each, welded, stats.bodies, stats.triangles, double(stats.bytes) / 1024,
                           strike_note);
}

void verify_water(const boat::boat_layout& layout) {
  interior boat_world(layout);
  auto& w = boat_world;
  auto& water = w.water;
  auto& controls = w.controls;
  const auto& state = w.waters;
  auto& model = w.model;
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
  // Стыковочный шлюз: открытый при захвате наружный люк выходит в сухой аванпост, моря за ним нет.
  if (const auto& lock = layout.dock_lock) {
    model.start(state);
    model.advance(w.view, state, w.hull, deep_sea, false);
    if (!w.hull.toggle_opening(w.view, lock->outer, w.around(), model.lock(controls, true)))
      error{}("boat verify '{}': the latched dock lock did not open its outer hatch under the sea", layout.name);
    for (int tick = 0; tick < 300; ++tick) model.advance(w.view, state, w.hull, deep_sea, false);
    if (model.level(lock->chamber) > 0)
      error{}("boat verify '{}': the dock lock open to the outpost took {:.3f} m of sea", layout.name, model.level(lock->chamber));
    w.hull.toggle_opening(w.view, lock->outer, w.around(), model.lock(controls, true));
    lock_note += std::format("; dock lock '{}' open to the outpost stays dry", layout.compartments[size_t(lock->chamber)].id);
  }
  std::cout << std::format("Coastal water: {:.2f} m³ kept while spreading ({:.3f} m³ left the passage); '{}' fills to the sea's "
                           "head under {:.0f} m, {} shut doors keep their neighbours dry; {}\n",
                           poured, spread, flooded.id, deep_sea, dry_behind, lock_note);
}

// Тело в воде (boat_crew.h): упавший сам встаёт на сухом полу, выведенный из строя лежит, первичный напор из пробоины сбивает
// стоящего у неё, над глубиной идущий ложится пловцом, а упавшая там кукла всплывает пловцом.
void verify_crew(const boat::boat_layout& layout) {
  using boat::Vec3;
  const auto spawn_room = layout.locate(layout.spawn + Vec3(0, .2f, 0));
  const auto settle = [](interior& w) {
    for (int tick = 0; tick < 60; ++tick) w.step({});
  };
  const auto ticks_until = [](interior& w, const int limit, const boat::walk_input& input, const auto& done) {
    int ticks = 0;
    for (; ticks < limit && !done(); ++ticks) w.step(input);
    return ticks;
  };

  // Упасть самому и встать на сухом полу.
  int rose = 0;
  {
    interior w(layout);
    settle(w);
    w.step({.fall = true});
    if (!w.lying()) error{}("boat verify '{}': the crew member did not fall as the doll on purpose", layout.name);
    rose = ticks_until(w, 600, {}, [&] { return w.stance.mode == boat::crew_mode::upright; });
    for (int tick = 0; tick < 30; ++tick) w.step({});
    const auto feet = w.feet();
    if (w.stance.mode != boat::crew_mode::upright || !w.actor.grounded() || layout.locate(feet + Vec3(0, .2f, 0)) != spawn_room)
      error{}("boat verify '{}': the doll fallen at the spawn did not stand up in '{}' in 10 s: mode {}, grounded {}, feet "
              "({:.2f}, {:.2f}, {:.2f})", layout.name, layout.region_name(spawn_room), int(w.stance.mode), w.actor.grounded(),
              feet.GetX(), feet.GetY(), feet.GetZ());
  }

  // Выведенный из строя падает и не встаёт.
  {
    interior w(layout);
    settle(w);
    w.disabled = true;
    for (int tick = 0; tick < 600; ++tick) w.step({});
    if (!w.lying()) error{}("boat verify '{}': the crew member out of action did not lie as the doll", layout.name);
  }

  // Первичный напор: стоящий в струе из пробоины под 60 м моря падает куклой.
  float knocked_by = 0;
  {
    interior w(layout);
    settle(w);
    w.sea = 60;
    w.flowing = true;
    w.model.advance(w.view, w.waters, w.hull, w.sea, false);
    const boat::jet* strongest = nullptr;
    for (const auto& stream : w.model.jets()) {
      if (!stream.spray && size_t(layout.locate(stream.mouth)) < layout.compartments.size() &&
          (!strongest || stream.flow > strongest->flow))
        strongest = &stream;
    }
    if (!strongest) error{}("boat verify '{}': the set's hits under the sea give no jet into a room", layout.name);
    const auto stream = *strongest;
    const auto room = layout.locate(stream.mouth);
    std::optional<Vec3> stand;
    for (float along = .5f; along < 3 && !stand; along += .1f) {
      const auto point = stream.mouth + stream.axis * along;
      const auto ground = w.hull.floor_under(point + Vec3(0, .3f, 0));
      if (!ground || point.GetY() - *ground > 1.6f || point.GetY() < *ground) continue;
      const auto feet = Vec3(point.GetX(), *ground + .02f, point.GetZ());
      if (layout.locate(feet + Vec3(0, .2f, 0)) == room) stand = feet;
    }
    if (!stand) error{}("boat verify '{}': nowhere to stand in the jet into '{}'", layout.name, layout.region_name(room));
    w.actor->SetPosition(JPH::RVec3(*stand));
    w.actor.refresh(w.stepping);
    ticks_until(w, 60, {}, [&] {
      knocked_by = std::max(knocked_by, w.stance.force);
      return w.lying();
    });
    if (!w.lying())
      error{}("boat verify '{}': the jet into '{}' did not knock down the crew member standing in it (at most {:.0f} N, "
              "knockdown {:.0f} N)", layout.name, layout.region_name(room), knocked_by, layout.knockdown);
  }

  // Над глубиной: вода на 1,9 м над полом у места появления; идущий ложится пловцом, кукла всплывает пловцом.
  int surfaced = 0;
  {
    interior w(layout);
    settle(w);
    const float surface = w.feet().GetY() + 1.9f;
    for (size_t i = 0; i < layout.compartments.size(); ++i) {
      const auto& room = layout.compartments[i];
      w.water.volume[i] = room.volume_at(std::clamp(surface, room.floor, room.top) - room.floor);
    }
    w.model.advance(w.view, w.waters, w.hull, w.sea, false);
    const float deep = w.model.surface_at(w.feet() + Vec3(0, .2f, 0)) - w.feet().GetY();
    if (deep < layout.handling.neck_m + .2f)
      error{}("boat verify '{}': '{}' holds only {:.2f} m of water over the floor at the spawn", layout.name,
              layout.region_name(spawn_room), deep);
    ticks_until(w, 120, {.direction = Vec3(0, 0, 1)}, [&] { return w.stance.swim; });
    if (!w.stance.swim) error{}("boat verify '{}': the crew member in {:.2f} m of water did not swim", layout.name, deep);
    w.step({.fall = true});
    if (!w.lying()) error{}("boat verify '{}': the swimmer did not fall as the doll on purpose", layout.name);
    surfaced = ticks_until(w, 1200, {}, [&] { return w.stance.mode != boat::crew_mode::fallen; });
    if (w.lying() || !w.stance.swim)
      error{}("boat verify '{}': the doll over {:.2f} m of water did not come up as a swimmer in 20 s (mode {})", layout.name,
              deep, int(w.stance.mode));
  }

  std::cout << std::format("Coastal crew: the doll rises in {:.1f} s, the crew member out of action lies, a jet of {:.0f} N "
                           "knocks down (knockdown {:.0f} N), deep water is swum and the doll there surfaces as a swimmer "
                           "in {:.1f} s\n", rose * boat::tick_seconds, knocked_by, layout.knockdown,
                           surfaced * boat::tick_seconds);
}

int main() {
  const devils_engine::kinesis::runtime physics;
  const auto coastal = load_coastal();
  verify_coastal(coastal);
  verify_hull(coastal);
  verify_water(coastal);
  verify_crew(coastal);
  verify_refusals();
  return 0;
}
