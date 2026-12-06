#include "lab.h"
#include "model_import.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>
#include <iostream>
#include <numbers>
#include <unordered_map>

#include "devils_engine/bindings/data_conversion.h"
#include "devils_engine/playground/resource_session.h"
#include "devils_engine/utils/error.h"

namespace devils_engine::phy05 {
namespace {

using vec = std::array<float, 3>;
using range = std::array<float, 2>;
using utils::error;

struct box_document {
  vec centre, half;
  uint32_t paint;
  std::optional<std::array<float, 4>> rotation;
  std::optional<bool> roof;
};

struct slab_document {
  range x, z;
  float level;
  uint32_t paint;
  bool roof;
};

struct wall_document {
  range span, height;
  float at;
  std::string normal;
  uint32_t paint;
};

struct frame_document {
  std::string passage;
  range span;
  float top;
  uint32_t paint;
};

struct aperture_document {
  std::string kind, node;
  range size;
  std::array<std::array<float, 3>, last_damage_stage + 1> stages;
  std::optional<std::array<uint32_t, 2>> grid;
  std::optional<std::vector<uint32_t>> initial_tiles;
};

struct room_document {
  std::string id, name;
  std::optional<range> x, z;
  std::optional<float> floor, top;
  std::optional<std::string> volume_node;
  uint32_t paint;
  bool in_hull;
  std::optional<bool> service;
};

struct passage_document {
  std::string id, name, kind, a, b, normal;
  vec centre;
  float width, clearance;
  bool open;
  std::optional<std::string> interlock, dry, filled;
  std::optional<bool> dock, draining;
};

struct repair_document {
  std::string id, name, room;
  std::optional<box_document> panel;
  std::optional<std::string> panel_node, access_node, deck;
  std::optional<uint32_t> initial_damage;
  std::optional<aperture_document> aperture;
};

struct equipment_document {
  std::string kind, name;
  box_document model;
  bool collision;
  std::optional<std::string> anchor, room, access_node, deck;
  std::optional<bool> initial_fault;
};

struct indicator_document {
  vec centre;
  std::string source;
};

struct bounds_document {
  vec min, max;
};

struct medium_document {
  std::string room;
  bounds_document area;
};

struct cutout_document {
  range z;
  std::array<int, 2> segment;
};

struct shell_document {
  float radius, parallel_half_length;
  uint32_t sides;
  std::vector<float> rings;
  std::vector<cutout_document> openings;
  vec fairing_scale;
};

struct lock_document {
  std::string room, inner, outer;
  float rate;
};

struct pump_document {
  std::string room;
  float rate;
};

struct systems_document {
  std::vector<std::string> pump_power, optic_power;
  std::optional<lock_document> wet_lock, dock_lock;
  std::optional<pump_document> pump;
};

struct deck_document {
  std::string id, name, node;
};

struct import_document {
  std::string file, hull;
  std::vector<deck_document> decks;
};

struct layout_document {
  std::string name;
  std::optional<shell_document> shell;
  std::optional<import_document> imported;
  vec spawn, cargo_spawn;
  float section_z, lower_floor, section_wall, section_headroom, outer_water, ladder_stop;
  std::optional<bounds_document> ladder, pool;
  std::vector<medium_document> media;
  std::vector<bounds_document> reserved;
  std::vector<room_document> compartments;
  std::vector<passage_document> passages;
  std::vector<repair_document> repairs;
  std::vector<equipment_document> equipment;
  std::vector<indicator_document> indicators;
  std::vector<slab_document> slabs;
  std::vector<wall_document> walls;
  std::vector<frame_document> frames;
  std::vector<box_document> boxes;
  systems_document systems;
};

constexpr std::array<std::string_view, size_t(device::count)> device_kinds{
  "reactor", "relay", "local", "pump", "dock", "dive_cycle", "optics", "light", "head"
};
constexpr std::array<std::string_view, 3> door_kinds{"door", "inner_hatch", "outer_hatch"};
constexpr std::array<std::string_view, 3> normal_axes{"x", "y", "z"};
constexpr float minimum_half_extent = .02f;
constexpr float max_position = 256;

bool reasonable(const float value) { return std::isfinite(value) && std::abs(value) <= max_position; }

Vec3 checked_vec(const vec& xyz, const std::string_view source, const std::string_view item) {
  if (!std::ranges::all_of(xyz, reasonable))
    error{}("{}: {} coordinate [{}, {}, {}] must be finite and within ±{} m", source, item, xyz[0], xyz[1], xyz[2], max_position);
  return {xyz[0], xyz[1], xyz[2]};
}

void check_range(const range& r, const std::string_view source, const std::string_view item) {
  if (!reasonable(r[0]) || !reasonable(r[1]) || r[1] - r[0] < .04f)
    error{}("{}: {} interval [{}, {}] must be ordered and at least 0.04 m wide", source, item, r[0], r[1]);
}

uint32_t checked_paint(const uint32_t color, const std::string_view source) {
  if (color > 0xffffff) error{}("{}: paint {} exceeds 0xFFFFFF", source, color);
  return color;
}

template <typename Enum, size_t N>
Enum enum_of(const std::array<std::string_view, N>& names, const std::string_view name, const std::string_view source,
             const std::string_view field) {
  const auto where = std::ranges::find(names, name);
  if (where == names.end()) error{}("{}: unknown {} '{}'", source, field, name);
  return Enum(where - names.begin());
}

template <typename Enum, typename T>
Enum index_of(const std::vector<T>& values, const std::string_view id) {
  const auto where = std::ranges::find(values, id, &T::id);
  if (where == values.end()) error{}("PHY05: unknown layout identifier '{}'", id);
  return Enum(where - values.begin());
}

template <typename Doc>
std::unordered_map<std::string, size_t> index_document(const std::vector<Doc>& entries, const std::string_view source,
                                                        const std::string_view kind) {
  if (entries.size() >= size_t(region::unassigned)) error{}("{}: {} count {} exceeds 251", source, kind, entries.size());
  std::unordered_map<std::string, size_t> indices;
  for (size_t i = 0; i < entries.size(); ++i) {
    if (entries[i].id.empty() || !indices.try_emplace(entries[i].id, i).second)
      error{}("{}: empty or repeated {} identifier '{}'", source, kind, entries[i].id);
  }
  return indices;
}

size_t resolve(const std::unordered_map<std::string, size_t>& table, const std::string& id,
               const std::string_view source, const std::string_view kind) {
  const auto found = table.find(id);
  if (found == table.end()) error{}("{}: {} '{}' is not declared", source, kind, id);
  return found->second;
}

bounds read_bounds(const bounds_document& doc, const std::string_view source, const std::string_view item) {
  const auto min = checked_vec(doc.min, source, item);
  const auto max = checked_vec(doc.max, source, item);
  if ((max - min).ReduceMin() < .04f) error{}("{}: {} bounds need positive width, height and length", source, item);
  return {min, max};
}

box read_box(const box_document& doc, const std::string_view source, const std::string_view item) {
  const auto centre = checked_vec(doc.centre, source, item);
  const auto half = checked_vec(doc.half, source, item);
  if (half.ReduceMin() < minimum_half_extent)
    error{}("{}: {} box half extent {} is below {}", source, item, half.ReduceMin(), minimum_half_extent);
  auto rotation = Quat::sIdentity();
  if (doc.rotation) {
    const auto& r = *doc.rotation;
    const auto rotation_axis = checked_vec({r[0], r[1], r[2]}, source, item);
    if (!reasonable(r[3]) || rotation_axis.IsNearZero()) error{}("{}: {} needs a finite angle and nonzero axis", source, item);
    rotation = Quat::sRotation(rotation_axis.Normalized(), r[3]);
  }
  return {centre, half, checked_paint(doc.paint, source), rotation, doc.roof.value_or(false)};
}

void build_shell(boat_layout& layout, const shell_document& shell, const std::string_view source) {
  if (shell.sides < 12 || shell.sides > 96 || shell.rings.size() < 3 || shell.rings.size() > 96)
    error{}("{}: hull needs 12–96 radial segments and 3–96 rings, got {} and {}",
            source, shell.sides, shell.rings.size());
  const float half_length = layout.radius + layout.parallel_half_length;
  if (!reasonable(layout.radius) || !reasonable(layout.parallel_half_length) || layout.radius < 1 ||
      layout.parallel_half_length < 0 || half_length > max_position ||
      std::abs(shell.rings.front() + half_length) > .001f || std::abs(shell.rings.back() - half_length) > .001f)
    error{}("{}: radius {}, middle half length {} and endpoint rings must describe a closed capsule",
            source, layout.radius, layout.parallel_half_length);
  for (const auto& opening : shell.openings) {
    check_range(opening.z, source, "hull opening");
    if (opening.segment[0] < 0 || opening.segment[1] > int(shell.sides) || opening.segment[0] >= opening.segment[1] ||
        std::ranges::find(shell.rings, opening.z[0]) == shell.rings.end() ||
        std::ranges::find(shell.rings, opening.z[1]) == shell.rings.end())
      error{}("{}: hull opening needs declared ring coordinates and increasing segment indices", source);
  }
  const auto point = [&](const float z, const uint32_t side) {
    const float angle = 2 * std::numbers::pi_v<float> * float(side % shell.sides) / shell.sides;
    const float r = layout.shell_radius(z);
    return Vec3(r * std::cos(angle), r * std::sin(angle), z);
  };
  for (size_t i = 1; i < shell.rings.size(); ++i) {
    const float aft = shell.rings[i - 1];
    const float fore = shell.rings[i];
    check_range({aft, fore}, source, "hull ring spacing");
    for (uint32_t side = 0; side < shell.sides; ++side) {
      const auto cut = std::ranges::any_of(shell.openings, [&](const cutout_document& opening) {
        return aft >= opening.z[0] && fore <= opening.z[1] &&
               int(side) >= opening.segment[0] && int(side) < opening.segment[1];
      });
      if (!cut) layout.shell.push_back({point(aft, side), point(fore, side), point(fore, side + 1), point(aft, side + 1)});
    }
  }
  if (layout.shell.empty()) error{}("{}: hull openings removed the entire shell", source);
}

void add_wall(std::vector<box>& boxes, const axis normal, const float at, const range span,
              const range height, const uint32_t paint) {
  if (span[1] - span[0] < .04f) return;
  const float middle = (span[0] + span[1]) * .5f;
  const float half = (span[1] - span[0]) * .5f;
  const float y = (height[0] + height[1]) * .5f;
  const float h = (height[1] - height[0]) * .5f;
  boxes.push_back(normal == axis::x ? box{{at, y, middle}, {.09f, h, half}, paint}
                                    : box{{middle, y, at}, {half, h, .09f}, paint});
}

void build_fixtures(boat_layout& layout, const layout_document& doc, const std::string_view source) {
  auto& boxes = layout.fixtures;
  for (const auto& slab : doc.slabs) {
    check_range(slab.x, source, "deck X");
    check_range(slab.z, source, "deck Z");
    if (!reasonable(slab.level)) error{}("{}: invalid deck level {}", source, slab.level);
    boxes.push_back({{(slab.x[0] + slab.x[1]) * .5f, slab.level - .10f, (slab.z[0] + slab.z[1]) * .5f},
      {(slab.x[1] - slab.x[0]) * .5f, .10f, (slab.z[1] - slab.z[0]) * .5f},
      checked_paint(slab.paint, source), Quat::sIdentity(), slab.roof});
  }
  for (const auto& wall : doc.walls) {
    check_range(wall.span, source, "wall span");
    check_range(wall.height, source, "wall height");
    const auto normal = enum_of<axis>(normal_axes, wall.normal, source, "wall normal");
    if (normal == axis::y || !reasonable(wall.at)) error{}("{}: invalid wall normal or position {}", source, wall.at);
    add_wall(boxes, normal, wall.at, wall.span, wall.height, checked_paint(wall.paint, source));
  }
  for (const auto& frame : doc.frames) {
    check_range(frame.span, source, frame.passage);
    const auto& door = layout.passages[size_t(layout.passage_index(frame.passage))];
    if (door.normal == axis::y) error{}("{}: '{}' horizontal frame uses slabs", source, frame.passage);
    const float at = door.centre[door.normal == axis::x ? 0 : 2];
    const float along = door.centre[door.normal == axis::x ? 2 : 0];
    const float floor = door.centre.GetY();
    const float header = floor + door.clearance;
    const float a = along - door.width * .5f;
    const float b = along + door.width * .5f;
    if (!reasonable(frame.top) || frame.top - header < .04f || a < frame.span[0] || b > frame.span[1])
      error{}("{}: frame '{}' does not contain its opening ({} to {}, top {})", source, frame.passage, a, b, frame.top);
    const auto paint = checked_paint(frame.paint, source);
    add_wall(boxes, door.normal, at, {frame.span[0], a}, {floor, frame.top}, paint);
    add_wall(boxes, door.normal, at, {b, frame.span[1]}, {floor, frame.top}, paint);
    auto lintel = door.shutter();
    lintel.centre.SetY((frame.top + header) * .5f);
    lintel.half.SetY((frame.top - header) * .5f);
    lintel.rgb = paint;
    boxes.push_back(lintel);
  }
  for (const auto& fixture : doc.boxes) {
    boxes.push_back(read_box(fixture, source, "fixture"));
  }
  const auto apertures = std::ranges::count_if(layout.patches, [](const hull_patch& patch) { return patch.aperture.has_value(); });
  if ((!layout.imported_shell && boxes.empty()) ||
      boxes.size() + layout.passages.size() + 4 * apertures + size_t(device::count) + 2 > 320)
    error{}("{}: fixture and passage counts {} and {} are outside the PHY05 Jolt budget", source, boxes.size(), layout.passages.size());
}

}

bool bounds::contains(const Vec3 point) const {
  return point.GetX() >= min.GetX() && point.GetX() < max.GetX() && point.GetY() >= min.GetY() &&
         point.GetY() < max.GetY() && point.GetZ() >= min.GetZ() && point.GetZ() < max.GetZ();
}

box doorway::shutter() const {
  constexpr std::array colors{0x557783u, 0xb98d58u, 0x559b95u};
  const auto color = colors[size_t(kind)];
  const float depth = kind == door_kind::outer_hatch ? .12f : .075f;
  if (normal == axis::y) return {centre, {width / 2, depth, clearance / 2}, color};
  return {centre + Vec3(0, clearance / 2, 0),
    normal == axis::x ? Vec3(depth, clearance / 2, width / 2) : Vec3(width / 2, clearance / 2, depth), color};
}

std::vector<box> damage_aperture::solid(const uint8_t stage) const {
  const auto& open = stages[stage];
  if (open.width == 0) return {inset};

  std::vector<box> parts;
  const float y = open.height / 2;
  const float z = open.width / 2;
  const float dy = (inset.half.GetY() - y) / 2;
  const float dz = (inset.half.GetZ() - z) / 2;
  for (const float side : {-1.0f, 1.0f}) {
    if (dy > 0) {
      parts.push_back({inset.centre + Vec3(0, (y + dy) * side, 0),
        {inset.half.GetX(), dy, inset.half.GetZ()}, inset.rgb});
    }
    if (dz > 0) {
      parts.push_back({inset.centre + Vec3(0, 0, (z + dz) * side),
        {inset.half.GetX(), y, dz}, inset.rgb});
    }
  }
  return parts;
}

float boat_layout::shell_radius(const float z) const {
  const float cap = std::max(0.0f, std::abs(z) - parallel_half_length);
  return std::sqrt(std::max(0.0f, radius * radius - cap * cap));
}

float boat_layout::beam_at(const float z, const float y) const {
  const float local_radius = shell_radius(z);
  return std::sqrt(std::max(0.0f, local_radius * local_radius - y * y));
}

region boat_layout::locate(const Vec3 point) const {
  for (const auto& zone : media) {
    if (zone.area.contains(point)) return zone.medium;
  }
  for (size_t i = 0; i < compartments.size(); ++i) {
    const auto& room = compartments[i];
    if (room.mesh ? room.mesh->contains(point) :
        bounds{{room.x_min, room.floor - .12f, room.z_min}, {room.x_max, room.top, room.z_max}}.contains(point))
      return region(i);
  }
  return region::unassigned;
}

region boat_layout::region_index(const std::string_view id) const {
  if (id == "outside") return region::outside;
  if (id == "upper_access") return region::upper_access;
  return index_of<region>(compartments, id);
}
passage boat_layout::passage_index(const std::string_view id) const { return index_of<passage>(passages, id); }
patch boat_layout::patch_index(const std::string_view id) const { return index_of<patch>(patches, id); }

std::string_view boat_layout::region_name(const region where) const {
  if (where == region::outside) return "Test pool";
  if (where == region::upper_access) return "Crown access";
  return size_t(where) < compartments.size() ? std::string_view(compartments[size_t(where)].name) : "Outside compartments";
}

std::string_view boat_layout::name_of(const target item) const {
  switch (item.kind) {
    case target_kind::door: return passages.at(item.index).name;
    case target_kind::hull: return patches.at(item.index).name;
    case target_kind::device: return devices.at(item.index)->name;
  }
  return {};
}

boat_layout parse_layout(const std::string_view tavl, const std::string_view source) {
  sol::state lua;
  const auto doc = bindings::from_lua<layout_document>(bindings::tavl_to_lua(lua, tavl));
  boat_layout result;
  result.name = doc.name;
  if (bool(doc.shell) == bool(doc.imported)) error{}("{}: choose a procedural shell or an imported GLB", source);
  std::unique_ptr<glb_model> asset;
  if (doc.imported) {
    const auto& imported = *doc.imported;
    asset = std::make_unique<glb_model>(std::filesystem::path(source).parent_path() / imported.file);
    const auto faces = asset->mesh(imported.hull);
    result.imported_shell = extent_of(faces);
    const auto size = result.imported_shell->max - result.imported_shell->min;
    result.radius = std::max(size.GetX(), size.GetY()) / 2;
    result.parallel_half_length = std::max(0.0f, size.GetZ() / 2 - result.radius);
    result.fairing_scale = Vec3::sOne();
    for (const auto& [a, b, c] : faces) {
      result.shell.push_back({a, c, b, b});
    }
  } else {
    result.radius = doc.shell->radius;
    result.parallel_half_length = doc.shell->parallel_half_length;
    result.fairing_scale = checked_vec(doc.shell->fairing_scale, source, "fairing scale");
    if (result.fairing_scale.ReduceMin() < 1) error{}("{}: the fairing scale must enclose the pressure hull", source);
    build_shell(result, *doc.shell, source);
  }
  const auto require_asset = [&](const std::string_view node) -> const glb_model& {
    if (!asset) error{}("{}: node '{}' requires an imported GLB", source, node);
    return *asset;
  };
  result.spawn = checked_vec(doc.spawn, source, "spawn");
  result.cargo_spawn = checked_vec(doc.cargo_spawn, source, "cargo spawn");
  result.section_z = doc.section_z;
  result.lower_floor = doc.lower_floor;
  result.section_wall = doc.section_wall;
  result.section_headroom = doc.section_headroom;
  result.outer_water = doc.outer_water;
  result.ladder_stop = doc.ladder_stop;
  for (const auto value : {doc.section_z, doc.lower_floor, doc.section_wall, doc.section_headroom, doc.outer_water, doc.ladder_stop}) {
    if (!reasonable(value)) error{}("{}: invalid deck, section or water value {}", source, value);
  }
  if (doc.outer_water <= 0) error{}("{}: pool level must be positive", source);
  if (doc.ladder) result.ladder = read_bounds(*doc.ladder, source, "ladder");
  if (doc.pool) result.pool = read_bounds(*doc.pool, source, "pool");

  const auto zones = index_document(doc.compartments, source, "compartment");
  const auto portals = index_document(doc.passages, source, "passage");
  index_document(doc.repairs, source, "repair");
  if (zones.empty()) error{}("{}: at least one compartment is required", source);
  const auto get_region = [&](const std::string& id) {
    if (id == "outside") return region::outside;
    if (id == "upper_access") return region::upper_access;
    return region(resolve(zones, id, source, "compartment"));
  };
  const auto get_passage = [&](const std::string& id) {
    return passage(resolve(portals, id, source, "passage"));
  };
  for (const auto reserved_name : {"outside", "upper_access"}) {
    if (zones.contains(reserved_name)) error{}("{}: compartment identifier '{}' is reserved", source, reserved_name);
  }
  for (const auto& room : doc.compartments) {
    range x{}, z{}, y{};
    std::optional<volume_mesh> mesh;
    if (room.volume_node) {
      if (room.x || room.z || room.floor || room.top) error{}("{}: '{}' has two volume definitions", source, room.id);
      mesh = closed_volume(require_asset(*room.volume_node).mesh(*room.volume_node), *room.volume_node);
      const auto& [min, max] = mesh->extents;
      x = {min.GetX(), max.GetX()};
      y = {min.GetY(), max.GetY()};
      z = {min.GetZ(), max.GetZ()};
    } else {
      if (!room.x || !room.z || !room.floor || !room.top)
        error{}("{}: '{}' needs volume_node or four explicit bounds", source, room.id);
      x = *room.x;
      y = {*room.floor, *room.top};
      z = *room.z;
    }
    check_range(x, source, room.id);
    check_range(y, source, room.id);
    check_range(z, source, room.id);
    result.compartments.push_back({room.id, room.name, x[0], x[1], z[0], z[1], y[0], y[1],
      checked_paint(room.paint, source), room.in_hull, room.service.value_or(false), std::move(mesh)});
  }

  if (doc.imported) {
    index_document(doc.imported->decks, source, "deck");
    for (const auto& sheet : doc.imported->decks) {
      const auto faces = asset->mesh(sheet.node);
      const auto outline = footprint(faces, sheet.node);
      const float y = faces[0][0].GetY();
      deck_plan deck{sheet.id, sheet.name, y, {}};
      for (size_t i = 0; i < result.compartments.size(); ++i) {
        const auto& room = result.compartments[i];
        if (y + .04f < room.floor || y + .04f >= room.top) continue;
        auto section = room.mesh ? room.mesh->section(y + .04f) :
          std::vector<Vec3>{{room.x_min, 0, room.z_min}, {room.x_max, 0, room.z_min},
                            {room.x_max, 0, room.z_max}, {room.x_min, 0, room.z_max}};
        auto overlap = intersect_footprints(std::move(section), outline);
        if (!overlap.empty()) deck.rooms.push_back({region(i), std::move(overlap)});
      }
      if (deck.rooms.empty()) error{}("{}: deck '{}' has no compartment under its walkable polygon", source, sheet.id);
      for (auto face : faces) {
        if ((face[1] - face[0]).Cross(face[2] - face[0]).GetY() < 0) std::swap(face[1], face[2]);
        result.shell.push_back({face[0], face[1], face[2], face[2]});
      }
      result.decks.push_back(std::move(deck));
    }
  }
  const auto actual_region = [&](const std::string& id) {
    return region(resolve(zones, id, source, "water compartment"));
  };
  for (const auto& door : doc.passages) {
    if (door.width < .04f || door.clearance < .04f || !reasonable(door.width) || !reasonable(door.clearance))
      error{}("{}: opening '{}' has invalid width {} or clearance {}", source, door.id, door.width, door.clearance);
    const auto a = get_region(door.a);
    const auto b = get_region(door.b);
    if (a != b && (size_t(a) >= zones.size() || (size_t(b) >= zones.size() && b != region::outside)))
      error{}("{}: '{}' has an unsupported pair of flow endpoints", source, door.id);
    result.passages.push_back({door.id, door.name, enum_of<door_kind>(door_kinds, door.kind, source, "door kind"), a, b,
      checked_vec(door.centre, source, door.id), door.width, door.clearance,
      enum_of<axis>(normal_axes, door.normal, source, "door normal"), door.open,
      door.interlock ? std::optional(get_passage(*door.interlock)) : std::nullopt,
      door.dry ? std::optional(actual_region(*door.dry)) : std::nullopt,
      door.filled ? std::optional(actual_region(*door.filled)) : std::nullopt,
      door.dock.value_or(false), door.draining.value_or(false)});
  }
  for (size_t i = 0; i < result.passages.size(); ++i) {
    const auto& door = result.passages[i];
    if (!door.interlock) continue;
    const auto& peer = result.passages[size_t(*door.interlock)];
    if (size_t(*door.interlock) == i || peer.interlock != passage(i) || (door.open_at_start && peer.open_at_start))
      error{}("{}: '{}' and '{}' must interlock each other with at most one initially open", source, door.id, peer.id);
  }
  const auto read_access = [&](const std::string_view id, const region owner,
                               const std::optional<std::string>& node, const std::optional<std::string>& deck_id)
                               -> std::optional<repair_access> {
    if (!node && !deck_id) return std::nullopt;
    if (!node || !deck_id) error{}("{}: '{}' needs both access_node and deck", source, id);
    const auto deck = index_of<size_t>(result.decks, *deck_id);
    const auto feet = require_asset(*node).origin(*node);
    const auto& plan = result.decks[deck];
    const auto inside = [&](const floor_outline& part) {
      if (part.room != owner) return false;
      for (size_t i = 0; i < part.contour.size(); ++i) {
        const auto a = part.contour[i], b = part.contour[(i + 1) % part.contour.size()];
        if ((b - a).Cross(feet - a).GetY() > .001f) return false;
      }
      return true;
    };
    if (std::abs(feet.GetY() - plan.level) > .1f || !std::ranges::any_of(plan.rooms, inside))
      error{}("{}: '{}' access is outside its named room and deck", source, id);
    return repair_access{deck, feet};
  };
  for (const auto& repair : doc.repairs) {
    const auto read_panel = [&]() {
      if (!repair.panel) error{}("{}: '{}' needs a repair panel", source, repair.id);
      auto panel = read_box(*repair.panel, source, repair.id);
      if (repair.panel_node) panel.centre += require_asset(*repair.panel_node).origin(*repair.panel_node);
      return panel;
    };
    const auto condition = repair.initial_damage.value_or(0);
    if (condition > last_damage_stage) error{}("{}: '{}' has invalid initial damage {}", source, repair.id, condition);
    const auto owner = actual_region(repair.room);
    const auto access = read_access(repair.id, owner, repair.access_node, repair.deck);
    if (!repair.aperture) {
      result.patches.push_back({repair.id, repair.name, owner, read_panel(), access, uint8_t(condition), {}});
    } else {
      const auto& doc = *repair.aperture;
      const auto kind = enum_of<aperture_kind>(std::array<std::string_view, 2>{"plating", "glass"}, doc.kind, source, "aperture kind");
      const auto [columns, rows] = doc.grid.value_or(std::array{1u, 1u});
      if (columns == 0 || rows == 0 || uint64_t(columns) * rows > 251 ||
          (doc.grid && (kind != aperture_kind::plating || repair.initial_damage || repair.panel || repair.panel_node)) ||
          (doc.initial_tiles && (!doc.grid || doc.initial_tiles->size() != size_t(columns) * rows)))
        error{}("{}: '{}' has invalid aperture grid {} × {} or initial tile states", source, repair.id, columns, rows);
      const float width = doc.size[0] / float(columns);
      const float height = doc.size[1] / float(rows);
      if (!reasonable(doc.size[0]) || !reasonable(doc.size[1]) || width < .04f || height < .04f)
        error{}("{}: '{}' has invalid aperture size {} × {} for {} × {} tiles",
          source, repair.id, doc.size[0], doc.size[1], columns, rows);
      const auto centre = require_asset(doc.node).origin(doc.node);
      const auto& room = result.compartments[size_t(owner)];
      const float inward = (room.x_min + room.x_max) / 2 < centre.GetX() ? -1.0f : 1.0f;
      damage_aperture aperture{kind, {centre, {.075f, height / 2, width / 2},
        kind == aperture_kind::glass ? 0x74b0c2u : 0x486775u}, inward, {}};
      aperture_stage previous{0, 0, 0};
      for (size_t i = 0; i < doc.stages.size(); ++i) {
        const auto [stage_width, stage_height, flow] = doc.stages[i];
        const float w = doc.grid ? stage_width * width : stage_width;
        const float h = doc.grid ? stage_height * height : stage_height;
        if (!reasonable(w) || !reasonable(h) || !reasonable(flow) || w < previous.width || h < previous.height ||
            flow < previous.inflow || w > width || h > height || (w == 0) != (h == 0) ||
            (w == 0 && flow != 0) || (i == 0 && w != 0) || (i == 1 && kind == aperture_kind::glass && w != 0) ||
            (doc.grid && i == last_damage_stage && (w != width || h != height)) ||
            (w > 0 && (h < .04f || (width - w > 0 && width - w < .08f) || (height - h > 0 && height - h < .08f))))
          error{}("{}: '{}' has invalid aperture stage {} with opening {} × {} and inflow {}",
            source, repair.id, i, w, h, flow);
        previous = {w, h, flow};
        aperture.stages[i] = previous;
      }
      if (!doc.grid) {
        result.patches.push_back({repair.id, repair.name, owner, read_panel(), access, uint8_t(condition), aperture});
        continue;
      }

      const auto start = result.patches.size();
      if (start + size_t(rows) * columns >= size_t(region::unassigned))
        error{}("{}: '{}' aperture grid exceeds the repair target budget", source, repair.id);
      for (uint32_t row = 0; row < rows; ++row) {
        for (uint32_t col = 0; col < columns; ++col) {
          const auto tile_index = row * columns + col;
          const auto damage = doc.initial_tiles ? (*doc.initial_tiles)[tile_index] : 0;
          if (damage > last_damage_stage)
            error{}("{}: '{}' tile ({}, {}) has invalid initial damage {}", source, repair.id, col, row, damage);
          auto tile = aperture;
          tile.inset.centre += Vec3(0, (float(row) + .5f - float(rows) / 2) * height,
            (float(col) + .5f - float(columns) / 2) * width);
          const auto index = start + tile_index;
          if (col > 0) tile.neighbours[0] = patch(index - 1);
          if (col + 1 < columns) tile.neighbours[1] = patch(index + 1);
          if (row > 0) tile.neighbours[2] = patch(index - columns);
          if (row + 1 < rows) tile.neighbours[3] = patch(index + columns);
          result.patches.push_back({std::format("{}.{}.{}", repair.id, col, row),
            std::format("{} [{}, {}]", repair.name, col + 1, row + 1), owner, tile.inset, access, uint8_t(damage), tile});
        }
      }
    }
  }
  index_document(result.patches, source, "resolved repair");
  for (const auto& zone : doc.media) {
    result.media.push_back({read_bounds(zone.area, source, zone.room), get_region(zone.room)});
  }
  for (const auto& area : doc.reserved) {
    result.reserved.push_back(read_bounds(area, source, "reserved volume"));
  }
  if (result.locate(result.spawn) == region::unassigned)
    error{}("{}: player spawn does not belong to a compartment", source);
  for (const auto& equipment : doc.equipment) {
    const auto kind = enum_of<device>(device_kinds, equipment.kind, source, "device kind");
    auto& entry = result.devices[size_t(kind)];
    if (entry) error{}("{}: device kind '{}' appears twice", source, equipment.kind);
    auto model = read_box(equipment.model, source, equipment.kind);
    if (equipment.anchor) model.centre += require_asset(*equipment.anchor).origin(*equipment.anchor);
    const bool repairable = kind == device::local || kind == device::relay || kind == device::head;
    if (!repairable && (equipment.initial_fault || equipment.access_node || equipment.deck))
      error{}("{}: device '{}' does not support repair in PHY05", source, equipment.kind);
    std::optional<repair_access> access;
    if (equipment.access_node || equipment.deck) {
      if (!equipment.room) error{}("{}: '{}' repair access needs a room", source, equipment.kind);
      access = read_access(equipment.kind, actual_region(*equipment.room), equipment.access_node, equipment.deck);
    }
    entry = phy05::equipment{equipment.name, model, equipment.collision, equipment.initial_fault.value_or(false), access};
  }
  const auto present_device = [&](const std::string_view id) {
    const auto kind = enum_of<device>(device_kinds, id, source, "device reference");
    if (!result.devices[size_t(kind)]) error{}("{}: device reference '{}' is absent", source, id);
    return kind;
  };
  const auto power = [&](const std::vector<std::string>& names, std::vector<device>& path) {
    for (const auto& id : names) {
      const auto kind = present_device(id);
      if (kind != device::reactor && kind != device::relay && kind != device::local)
        error{}("{}: '{}' is not a power source or feed", source, id);
      path.push_back(kind);
    }
  };
  power(doc.systems.pump_power, result.pump_power);
  power(doc.systems.optic_power, result.optic_power);
  for (const auto& lamp : doc.indicators) {
    result.indicators.push_back({checked_vec(lamp.centre, source, "indicator"), present_device(lamp.source)});
  }
  const auto read_lock = [&](const lock_document& lock) {
    const auto inner = get_passage(lock.inner);
    const auto outer = get_passage(lock.outer);
    const auto chamber = actual_region(lock.room);
    if (!(lock.rate > 0 && reasonable(lock.rate)) || result.passages[size_t(inner)].interlock != outer ||
        result.passages[size_t(inner)].b != chamber || result.passages[size_t(outer)].a != chamber)
      error{}("{}: invalid chamber '{}' with passages '{}' and '{}' or cycle rate {}", source, lock.room, lock.inner, lock.outer, lock.rate);
    return lock_cycle{chamber, inner, outer, lock.rate};
  };
  if (doc.systems.wet_lock) {
    present_device("dive_cycle");
    result.wet_lock = read_lock(*doc.systems.wet_lock);
    if (!result.pool || result.passages[size_t(result.wet_lock->outer)].b != region::outside)
      error{}("{}: wet lock needs a pool and an outer door connected to outside", source);
  }
  if (doc.systems.dock_lock) {
    present_device("dock");
    result.dock_lock = read_lock(*doc.systems.dock_lock);
  }
  for (const auto& door : result.passages) {
    if ((door.require_filled || door.require_draining) && !result.wet_lock)
      error{}("{}: '{}' refers to an absent wet lock cycle", source, door.id);
    if (door.require_dock && !result.dock_lock)
      error{}("{}: '{}' refers to an absent dock lock cycle", source, door.id);
  }
  if (doc.systems.pump) {
    const auto& item = *doc.systems.pump;
    if (!(item.rate > 0 && reasonable(item.rate))) error{}("{}: invalid pump rate {}", source, item.rate);
    present_device("pump");
    result.pump = pump_outlet{actual_region(item.room), item.rate};
  }

  build_fixtures(result, doc, source);
  return result;
}

std::string read_layout_source(const std::string_view path) {
  if (!path.empty()) {
    const std::filesystem::path file(path);
    auto source = playground::read_text_input(file);
    if (!source) error{}("PHY05: could not read layout '{}'", path);
    return std::move(*source);
  }
  const std::filesystem::path module(PHY05_RESOURCES);
  playground::resource_session session(module);
  session.register_text("layout");
  session.parse({module});
  return session.text("layout/capsule:1");
}

void print_layout_report(const boat_layout& layout) {
  if (layout.imported_shell) {
    const auto size = layout.imported_shell->max - layout.imported_shell->min;
    std::cout << std::format("{} | Imported GLB {:.2f} × {:.2f} m | {} decks, {} rooms, {} passages\n",
      layout.name, size.GetZ(), size.GetX(), layout.decks.size(), layout.compartments.size(), layout.passages.size());
    for (const auto& room : layout.compartments) {
      std::cout << std::format("{} | {:.2f} m³\n", room.name, room.volume_at(room.top - room.floor));
    }
    for (const auto& deck : layout.decks) {
      std::cout << std::format("{} | {} room outlines\n", deck.name, deck.rooms.size());
    }
    return;
  }
  const float end = layout.radius + layout.parallel_half_length;
  const float step = std::max(.25f, 2 * end / 220);
  const float cell_volume = step * step * step;
  std::array<float, 4> volume{};
  std::array<float, 3> unassigned_by_level{};
  for (float z = -end + step * .5f; z < end; z += step) {
    const float r = layout.shell_radius(z);
    for (float y = -r + step * .5f; y < r; y += step) {
      const float beam = layout.beam_at(z, y);
      for (float x = -beam + step * .5f; x < beam; x += step) {
        const Vec3 point(x, y, z);
        const auto room = layout.locate(point);
        const auto reserved = std::ranges::any_of(layout.reserved, [&](const bounds& area) { return area.contains(point); });
        const size_t category = size_t(room) < layout.compartments.size() ? (layout.compartments[size_t(room)].service ? 1 : 0) :
                                room == region::upper_access ? 0 : reserved ? 2 : 3;
        volume[category] += cell_volume;
        if (category == 3) {
          const size_t level = y < layout.lower_floor ? 0 : y < 0 ? 1 : 2;
          unassigned_by_level[level] += cell_volume;
        }
      }
    }
  }
  std::cout << std::format("{} | {:.1f} × {:.1f} m | {} rooms, {} passages, {} repair locations\n",
    layout.name, 2 * end, 2 * layout.radius, layout.compartments.size(), layout.passages.size(), layout.patches.size());
  std::cout << std::format("Envelope sampled at {:.2f} m | rooms {:.0f} | service {:.0f} | reserved {:.0f} | unassigned {:.0f} m³\n",
    step, volume[0], volume[1], volume[2], volume[3]);
  std::cout << std::format("Unassigned by height | below lower deck {:.0f} | between decks {:.0f} | main deck and above {:.0f} m³\n",
    unassigned_by_level[0], unassigned_by_level[1], unassigned_by_level[2]);
}

}
