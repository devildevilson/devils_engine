#include "boat_design.h"
#include "boat_import.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>
#include <iostream>
#include <limits>
#include <numbers>
#include <unordered_map>

#include "devils_engine/bindings/data_conversion.h"
#include "devils_engine/utils/fileio.h"
#include "devils_engine/utils/error.h"

namespace submarine_coop::boat {

namespace utils = devils_engine::utils;
namespace bindings = devils_engine::bindings;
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
  std::array<range, last_damage_stage + 1> stages;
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

struct ladder_document {
  vec min, max;
  float stop;
};

struct medium_document {
  std::string room;
  bounds_document area;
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

// Настил вместо сплошной палубы: секции длиной `length` вдоль лодки и `across` поперёк,
// `hold` — поток импульса струи снизу в ньютонах, который срывает секцию.
struct panels_document {
  float length;
  uint32_t across;
  float hold;
};

struct deck_document {
  std::string id, name, node;
  std::optional<panels_document> panels;
};

// Удар — либо круг-проба (`radius`, `crack`), либо узор профиля (`profile`, `seed`,
// `direction` для скребка).
struct hit_document {
  vec at;
  std::optional<float> radius;
  std::optional<bool> crack;
  std::optional<std::string> profile;
  std::optional<uint32_t> seed;
  std::optional<vec> direction;
};

// Профиль удара; размеры в метрах.
struct profile_document {
  std::string id, name;
  float core, wobble;
  uint32_t lobes;
  std::optional<float> stretch;
  float rim;
  uint32_t rays;
  float ray_length, follow;
  std::optional<bool> outward;
};

struct plating_document {
  float step;
  std::optional<std::vector<profile_document>> profiles;
  std::optional<std::vector<hit_document>> hits;
};

// Выносная часть корпуса: плавник, руль, винт, обтекатель. Обшивки и отсека у неё нет.
struct appendage_document {
  std::string node;
  std::optional<bool> collision;
  uint32_t paint;
};

// Наружный кожух: узлы GLB снаружи прочного корпуса (у каждого узла свой предел треугольников,
// подробный кожух делят на несколько); `absorb` — доля удара, которую берёт на себя целый кожух.
struct casing_document {
  std::vector<std::string> nodes;
  uint32_t paint;
  float absorb;
};

struct import_document {
  std::string file, hull;
  std::vector<deck_document> decks;
  std::optional<plating_document> plating;
  std::optional<std::vector<appendage_document>> appendages;
  std::optional<casing_document> casing;
};

// Костюмы экипажа: предел избыточного давления в барах; `bare_limit` — без костюма.
struct suit_document {
  std::string id, name;
  float limit;
};

// Игровые ручки воды на человеке; смысл — у `water_handling` в lab.h.
struct water_document {
  float surge_s, dry_f, neck_f, swimming_f, open_sea_p, grip_mps, neck_m, neck_mps, jet_fade_m;
};

struct crew_document {
  float bare_limit;
  std::vector<suit_document> suits;
  // Поток импульса струи на теле, который сбивает с ног, Н.
  float knockdown;
  water_document water;
};

// Пост экипажа на узле GLB: лицо поста относительно узла, в осях комплекта.
struct post_document {
  std::string id, label, node;
  vec top_left, across, down;
  std::optional<std::string> screen;
};

struct section_document {
  float z;
  range half;
};

// Грубая наружная форма для мира: сечения-прямоугольники вдоль хода вокруг оси на высоте `y`.
struct outer_document {
  float y;
  std::vector<section_document> sections;
};

struct layout_document {
  std::string name;
  std::vector<post_document> posts;
  outer_document outer;
  crew_document crew;
  std::optional<import_document> imported;
  vec spawn, cargo_spawn;
  std::optional<vec> item_spawn;
  float depth, discharge;
  float section_z, lower_floor, section_wall, section_headroom, outer_water;
  std::optional<bounds_document> pool;
  std::optional<std::vector<ladder_document>> ladders;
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

// Кожух из треугольников узла. Ни один треугольник не заходит внутрь отсека; перед ячейкой
// наружной обшивки — ближайший треугольник на луче по её нормали не дальше `casing_reach`.
// Кожух, прижатый к обшивке ближе `casing_least_gap`, — ошибка модели: зазора под ним нет.
constexpr float casing_reach = 1, casing_least_gap = .03f;

// `ends[k]` — конец треугольников узла `nodes[k]` в общем списке: отказ называет узел-виновник.
outer_casing read_casing(std::vector<triangle> faces, std::span<const std::string> nodes, std::span<const size_t> ends,
                         std::span<const compartment> rooms, const hull_grid& grid, const std::string_view source) {
  const auto node = [&](const size_t face) -> std::string_view {
    return nodes[size_t(std::ranges::upper_bound(ends, face) - ends.begin())];
  };
  outer_casing result{{}, std::move(faces), std::vector<int32_t>(grid.size(), -1),
                      std::vector<float>(grid.size(), 0), {}, {}, 0, 0};
  float z0 = std::numeric_limits<float>::max(), z1 = -z0;
  for (size_t index = 0; index < result.faces.size(); ++index) {
    const auto& face = result.faces[index];
    const auto centre = (face[0] + face[1] + face[2]) / 3;
    if ((face[1] - face[0]).Cross(face[2] - face[0]).LengthSq() < 1e-12f)
      error{}("{}: casing '{}' has a degenerate triangle at ({:.3f}, {:.3f}, {:.3f})", source, node(index),
              centre.GetX(), centre.GetY(), centre.GetZ());
    for (const auto& room : rooms) {
      const bool inside = room.mesh ?
        std::ranges::any_of(room.mesh->parts, [&](const auto& piece) {
          return std::ranges::all_of(piece.planes, [&](const auto& plane) { return plane.first.Dot(centre) - plane.second < -.01f; });
        }) :
        centre.GetX() > room.x_min + .01f && centre.GetX() < room.x_max - .01f && centre.GetY() > room.floor + .01f &&
        centre.GetY() < room.top - .01f && centre.GetZ() > room.z_min + .01f && centre.GetZ() < room.z_max - .01f;
      if (inside)
        error{}("{}: casing '{}' reaches into compartment '{}' at ({:.3f}, {:.3f}, {:.3f}); the casing stays outside "
                "the pressure hull", source, node(index), room.id, centre.GetX(), centre.GetY(), centre.GetZ());
    }
    for (const auto& p : face) {
      z0 = std::min(z0, p.GetZ());
      z1 = std::max(z1, p.GetZ());
    }
  }
  // Корзины по Z: луч ячейки проверяет только треугольники своих корзин.
  constexpr float bin = .5f;
  const auto bin_of = [&](const float z) { return size_t(std::clamp((z - z0) / bin, 0.0f, (z1 - z0) / bin)); };
  std::vector<std::vector<uint32_t>> bins(bin_of(z1) + 1);
  for (size_t i = 0; i < result.faces.size(); ++i) {
    const auto& f = result.faces[i];
    const auto [lo, hi] = std::minmax({f[0].GetZ(), f[1].GetZ(), f[2].GetZ()});
    for (size_t b = bin_of(lo); b <= bin_of(hi); ++b) bins[b].push_back(uint32_t(i));
  }
  size_t covered = 0;
  for (size_t i = 0; i < grid.size(); ++i) {
    const auto cell = tile(i);
    if (grid.strip(cell).outer != region::outside) continue;
    const auto from = grid.centre(cell), normal = grid.outward(cell);
    const auto [lo, hi] = std::minmax({from.GetZ(), from.GetZ() + normal.GetZ() * casing_reach});
    if (hi < z0 || lo > z1) continue;
    float nearest = casing_reach;
    int32_t found = -1;
    for (size_t b = bin_of(lo); b <= bin_of(hi); ++b) {
      for (const auto index : bins[b]) {
        // Möller–Trumbore: пересечение луча с треугольником с обеих сторон.
        const auto& f = result.faces[index];
        const auto e1 = f[1] - f[0], e2 = f[2] - f[0];
        const auto p = normal.Cross(e2);
        const float det = e1.Dot(p);
        if (std::abs(det) < 1e-9f) continue;
        const auto s = from - f[0];
        const float u = s.Dot(p) / det;
        if (u < 0 || u > 1) continue;
        const auto q = s.Cross(e1);
        const float v = normal.Dot(q) / det;
        if (v < 0 || u + v > 1) continue;
        const float t = e2.Dot(q) / det;
        if (t <= 0 || t >= nearest) continue;
        nearest = t;
        found = int32_t(index);
      }
    }
    if (found < 0) continue;
    if (nearest < casing_least_gap)
      error{}("{}: casing '{}' lies {:.3f} m from hull cell {} at ({:.3f}, {:.3f}, {:.3f}); it needs at least {} m of gap",
              source, node(size_t(found)), nearest, i, from.GetX(), from.GetY(), from.GetZ(), casing_least_gap);
    result.front[i] = found;
    result.clearance[i] = nearest;
    ++covered;
  }
  if (covered == 0) {
    std::string all;
    for (const auto& name : nodes) all += (all.empty() ? "" : ", ") + name;
    error{}("{}: casing '{}' covers no hull cell within {} m", source, all, casing_reach);
  }
  // Вершины — по совпадению с точностью до миллиметра; рёбра — пары вершин.
  std::unordered_map<uint64_t, uint32_t> vertex_of;
  std::vector<Vec3> normal_sum;
  std::vector<std::array<uint32_t, 3>> corners(result.faces.size());
  const auto key = [](const Vec3 p) {
    const auto q = [](const float v) { return uint64_t(int64_t(std::lround(v * 1000)) + (1 << 20)) & 0x1fffff; };
    return q(p.GetX()) | q(p.GetY()) << 21 | q(p.GetZ()) << 42;
  };
  for (size_t i = 0; i < result.faces.size(); ++i) {
    const auto& f = result.faces[i];
    const auto area_normal = (f[1] - f[0]).Cross(f[2] - f[0]);
    for (size_t c = 0; c < 3; ++c) {
      const auto [it, added] = vertex_of.try_emplace(key(f[c]), uint32_t(normal_sum.size()));
      if (added) normal_sum.push_back(Vec3::sZero());
      normal_sum[it->second] += area_normal;
      corners[i][c] = it->second;
    }
  }
  std::unordered_map<uint64_t, uint32_t> edge_owner;
  result.next.assign(result.faces.size(), {-1, -1, -1});
  for (size_t i = 0; i < result.faces.size(); ++i) {
    for (size_t c = 0; c < 3; ++c) {
      const auto a = corners[i][c], b = corners[i][(c + 1) % 3];
      const uint64_t edge = uint64_t(std::min(a, b)) << 32 | std::max(a, b);
      const auto [it, added] = edge_owner.try_emplace(edge, uint32_t(i * 3 + c));
      if (added) continue;
      const auto other = it->second;
      if (result.next[other / 3][other % 3] >= 0)
        error{}("{}: casing '{}' has an edge shared by more than two triangles near ({:.3f}, {:.3f}, {:.3f})", source, node(i),
                result.faces[i][c].GetX(), result.faces[i][c].GetY(), result.faces[i][c].GetZ());
      result.next[other / 3][other % 3] = int32_t(i);
      result.next[i][c] = int32_t(other / 3);
    }
  }
  result.normals.resize(result.faces.size());
  for (size_t i = 0; i < result.faces.size(); ++i) {
    for (size_t c = 0; c < 3; ++c) {
      result.normals[i][c] = normal_sum[corners[i][c]].NormalizedOr(Vec3::sAxisY());
    }
  }
  return result;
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
      boxes.size() + layout.passages.size() + 4 * apertures + size_t(device::count) + 3 > 320)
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

float doorway::sill() const { return centre.GetY(); }
float doorway::lintel() const { return normal == axis::y ? centre.GetY() : centre.GetY() + clearance; }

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

float impact_profile::extent() const {
  return core * (1 + wobble) + stretch / 2 + rim + 1.6f * ray_length;
}

std::vector<Vec3> deck_panel::points(const bool raised) const {
  std::vector<Vec3> result;
  for (const auto p : contour) {
    for (const float drop : {0.0f, -panel_thickness}) {
      const float dx = p.GetX() - hinge_x;
      if (!raised) {
        result.push_back(p + Vec3(0, drop, 0));
        continue;
      }
      // Поворот к борту: ширина от петли уходит вверх, толщина — внутрь лодки.
      result.push_back({hinge_x - drop * side, p.GetY() + dx * side, p.GetZ()});
    }
  }
  return result;
}

Vec3 deck_panel::centre() const {
  auto sum = Vec3::sZero();
  for (const auto p : contour) {
    sum += p;
  }
  return sum / float(contour.size());
}

bool deck_panel::covers(const Vec3 point) const {
  for (size_t i = 0; i < contour.size(); ++i) {
    const auto a = contour[i], b = contour[(i + 1) % contour.size()];
    if ((b - a).Cross(point - a).GetY() > .001f) return false;
  }
  return true;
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
    case target_kind::tile: return plating.strip(tile(item.index)).name;
    case target_kind::panel: return "Decking panel";
  }
  return {};
}

// Секции настила: контур отсека на палубе режется поперёк лодки на полосы длиной около
// `length` и вдоль — на `across` равных частей ширины палубы. Граница отсека всегда граница
// секции: поднятая секция не проходит сквозь переборку.
void build_panels(const panels_document& doc, const deck_plan& deck, const size_t deck_index, const std::string_view source,
                  std::vector<deck_panel>& out) {
  if (!(doc.length >= .3f && doc.length <= 3) || doc.across < 1 || doc.across > 4 || !(doc.hold > 0 && doc.hold < 1e6f))
    error{}("{}: deck '{}' panels need length 0.3–3 m, across 1–4 and a positive hold, got {}, {}, {}",
            source, deck.id, doc.length, doc.across, doc.hold);
  float x_min = 1e9f, x_max = -1e9f;
  for (const auto& part : deck.rooms) {
    for (const auto p : part.contour) {
      x_min = std::min(x_min, p.GetX());
      x_max = std::max(x_max, p.GetX());
    }
  }
  const float middle = (x_min + x_max) / 2;
  for (const auto& part : deck.rooms) {
    float z_min = 1e9f, z_max = -1e9f;
    for (const auto p : part.contour) {
      z_min = std::min(z_min, p.GetZ());
      z_max = std::max(z_max, p.GetZ());
    }
    const auto bands = std::max(1, int(std::lround((z_max - z_min) / doc.length)));
    for (int band = 0; band < bands; ++band) {
      const float z0 = z_min + (z_max - z_min) * float(band) / float(bands);
      const float z1 = z_min + (z_max - z_min) * float(band + 1) / float(bands);
      for (uint32_t column = 0; column < doc.across; ++column) {
        const float x0 = x_min + (x_max - x_min) * float(column) / float(doc.across);
        const float x1 = x_min + (x_max - x_min) * float(column + 1) / float(doc.across);
        const std::array<Vec3, 4> cell{Vec3(x0, 0, z0), Vec3(x1, 0, z0), Vec3(x1, 0, z1), Vec3(x0, 0, z1)};
        auto contour = intersect_footprints(part.contour, cell);
        if (contour.size() < 3) continue;
        float low = 1e9f, high = -1e9f, sum = 0;
        for (auto& p : contour) {
          p.SetY(deck.level);
          low = std::min(low, p.GetX());
          high = std::max(high, p.GetX());
          sum += p.GetX();
        }
        const bool left = sum / float(contour.size()) < middle;
        out.push_back({deck_index, part.room, std::move(contour), left ? low : high, left ? 1.0f : -1.0f, doc.hold});
      }
    }
  }
}

boat_layout parse_layout(const std::string_view tavl, const std::string_view source) {
  sol::state lua;
  const auto doc = bindings::from_lua<layout_document>(bindings::tavl_to_lua(lua, tavl));
  boat_layout result;
  result.name = doc.name;
  // У игры лодка всегда из GLB: процедурная капсула PHY05 сюда не переехала.
  if (!doc.imported) error{}("{}: a boat set needs an imported GLB (imported = {{ file = ..., hull = ... }})", source);
  std::unique_ptr<glb_model> asset;
  std::vector<triangle> skin;
  if (doc.imported) {
    const auto& imported = *doc.imported;
    // GLB лежит рядом с TAVL или глубже: абсолютный путь и выход наверх — отказ.
    const auto file = std::filesystem::path(imported.file).lexically_normal();
    if (file.empty() || file.is_absolute() || file.has_root_name() || *file.begin() == "..")
      error{}("{}: imported file '{}' must be a relative path inside the layout folder", source, imported.file);
    asset = std::make_unique<glb_model>(std::filesystem::path(source).parent_path() / file);
    skin = asset->mesh(imported.hull);
    result.imported_shell = extent_of(skin);
    const auto size = result.imported_shell->max - result.imported_shell->min;
    result.radius = std::max(size.GetX(), size.GetY()) / 2;
    result.parallel_half_length = std::max(0.0f, size.GetZ() / 2 - result.radius);
  }
  const auto require_asset = [&](const std::string_view node) -> const glb_model& {
    if (!asset) error{}("{}: node '{}' requires an imported GLB", source, node);
    return *asset;
  };
  result.spawn = checked_vec(doc.spawn, source, "spawn");
  result.cargo_spawn = checked_vec(doc.cargo_spawn, source, "cargo spawn");
  for (const auto& post : doc.posts) {
    const auto item = std::format("post '{}'", post.id);
    if (post.label.empty()) error{}("{}: {} has an empty label", source, item);
    result.posts.push_back({post.id, post.label,
                            require_asset(post.node).origin(post.node) + checked_vec(post.top_left, source, item),
                            checked_vec(post.across, source, item), checked_vec(post.down, source, item), post.screen});
  }
  if (doc.outer.sections.size() < 2)
    error{}("{}: the outer form needs at least two sections along the boat, it has {}", source, doc.outer.sections.size());
  for (size_t i = 0; i < doc.outer.sections.size(); ++i) {
    const auto& section = doc.outer.sections[i];
    if (!reasonable(section.z) || !reasonable(doc.outer.y) || !(section.half[0] > minimum_half_extent) ||
        !(section.half[1] > minimum_half_extent) || !reasonable(section.half[0]) || !reasonable(section.half[1]))
      error{}("{}: outer section {} at z = {} needs finite half sizes over {} m", source, i, section.z, minimum_half_extent);
    if (i > 0 && !(section.z > doc.outer.sections[i - 1].z))
      error{}("{}: outer section {} at z = {} does not follow section {} at z = {} along the boat", source, i, section.z,
              i - 1, doc.outer.sections[i - 1].z);
    for (const float x : {-section.half[0], section.half[0]}) {
      for (const float y : {-section.half[1], section.half[1]}) result.outer.push_back(Vec3(x, doc.outer.y + y, section.z));
    }
  }
  const float front = doc.outer.sections.back().z, back = doc.outer.sections.front().z;
  result.outer_centre = Vec3(0, doc.outer.y, (front + back) / 2);
  result.section_z = doc.section_z;
  result.lower_floor = doc.lower_floor;
  result.section_wall = doc.section_wall;
  result.section_headroom = doc.section_headroom;
  result.outer_water = doc.outer_water;
  for (const auto value : {doc.section_z, doc.lower_floor, doc.section_wall, doc.section_headroom, doc.outer_water}) {
    if (!reasonable(value)) error{}("{}: invalid deck, section or water value {}", source, value);
  }
  if (doc.outer_water <= 0) error{}("{}: pool level must be positive", source);
  result.depth = doc.depth;
  result.discharge = doc.discharge;
  if (!reasonable(result.depth) || result.depth < 0 || !(result.discharge > 0 && result.discharge <= 1))
    error{}("{}: depth {} must be within 0–{} m and discharge {} within (0, 1]", source, result.depth, max_position, result.discharge);
  if (doc.item_spawn) result.item_spawn = checked_vec(*doc.item_spawn, source, "item spawn");
  for (const auto& rungs : doc.ladders.value_or(std::vector<ladder_document>{})) {
    const auto area = read_bounds({rungs.min, rungs.max}, source, "ladder");
    if (!(rungs.stop >= area.min.GetY() && rungs.stop <= area.max.GetY()))
      error{}("{}: ladder stop {} is outside its height [{}, {}]", source, rungs.stop, area.min.GetY(), area.max.GetY());
    result.ladders.push_back({area, rungs.stop});
  }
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
      mesh = closed_volume(require_asset(*room.volume_node).mesh(*room.volume_node), source, *room.volume_node);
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
    for (const auto& item : doc.imported->appendages.value_or(std::vector<appendage_document>{})) {
      if (item.node == doc.imported->hull)
        error{}("{}: appendage node '{}' is the hull itself; list only the parts outside the pressure hull", source, item.node);
      if (std::ranges::any_of(result.appendages, [&](const appendage& other) { return other.node == item.node; }))
        error{}("{}: appendage node '{}' is listed twice", source, item.node);
      appendage part{item.node, {}, checked_paint(item.paint, source), item.collision.value_or(true)};
      for (const auto& face : asset->mesh(item.node)) {
        // Корень плавника касается обшивки; внутрь отсека выносная часть не заходит.
        const auto centre = (face[0] + face[1] + face[2]) / 3;
        for (const auto& room : result.compartments) {
          if (!room.mesh) continue;
          for (const auto& piece : room.mesh->parts) {
            if (std::ranges::all_of(piece.planes, [&](const auto& plane) { return plane.first.Dot(centre) - plane.second < -.01f; }))
              error{}("{}: appendage '{}' reaches into compartment '{}' at ({:.3f}, {:.3f}, {:.3f}); appendages stay outside "
                      "the pressure hull", source, item.node, room.id, centre.GetX(), centre.GetY(), centre.GetZ());
          }
        }
        part.faces.push_back({face[0], face[1], face[2], face[2]});
      }
      result.appendages.push_back(std::move(part));
    }
    // С сеткой обшивки корпус целиком состоит из ячеек; без неё обшивка — сплошная сетка модели.
    if (!doc.imported->plating) {
      for (const auto& [a, b, c] : skin) {
        result.shell.push_back({a, c, b, b});
      }
    }
    index_document(doc.imported->decks, source, "deck");
    for (const auto& sheet : doc.imported->decks) {
      const auto faces = asset->mesh(sheet.node);
      const auto outline = footprint(faces, sheet.node);
      const float y = faces[0][0].GetY();
      deck_plan deck{sheet.id, sheet.name, y, {}};
      for (size_t i = 0; i < result.compartments.size(); ++i) {
        const auto& room = result.compartments[i];
        if (y + .04f < room.floor || y + .04f >= room.top) continue;
        auto sections = room.mesh ? room.mesh->section(y + .04f) :
          std::vector<std::vector<Vec3>>{{{room.x_min, 0, room.z_min}, {room.x_max, 0, room.z_min},
                                          {room.x_max, 0, room.z_max}, {room.x_min, 0, room.z_max}}};
        for (auto& section : sections) {
          auto overlap = intersect_footprints(std::move(section), outline);
          if (!overlap.empty()) deck.rooms.push_back({region(i), std::move(overlap)});
        }
      }
      if (deck.rooms.empty()) error{}("{}: deck '{}' has no compartment under its walkable polygon", source, sheet.id);
      if (sheet.panels) {
        build_panels(*sheet.panels, deck, result.decks.size(), source, result.panels);
      } else {
        for (auto face : faces) {
          if ((face[1] - face[0]).Cross(face[2] - face[0]).GetY() < 0) std::swap(face[1], face[2]);
          result.shell.push_back({face[0], face[1], face[2], face[2]});
        }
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
      const float width = doc.size[0];
      const float height = doc.size[1];
      if (!reasonable(width) || !reasonable(height) || width < .04f || height < .04f)
        error{}("{}: '{}' has invalid aperture size {} × {}", source, repair.id, width, height);
      const auto centre = require_asset(doc.node).origin(doc.node);
      const auto& room = result.compartments[size_t(owner)];
      const float inward = (room.x_min + room.x_max) / 2 < centre.GetX() ? -1.0f : 1.0f;
      damage_aperture aperture{kind, {centre, {.075f, height / 2, width / 2},
        kind == aperture_kind::glass ? 0x74b0c2u : 0x486775u}, inward, {}};
      aperture_stage previous{0, 0};
      for (size_t i = 0; i < doc.stages.size(); ++i) {
        const auto [w, h] = doc.stages[i];
        if (!reasonable(w) || !reasonable(h) || w < previous.width || h < previous.height ||
            w > width || h > height || (w == 0) != (h == 0) || (i == 0 && w != 0) ||
            (i == 1 && kind == aperture_kind::glass && w != 0) ||
            (w > 0 && (h < .04f || (width - w > 0 && width - w < .08f) || (height - h > 0 && height - h < .08f))))
          error{}("{}: '{}' has invalid aperture stage {} with opening {} × {}", source, repair.id, i, w, h);
        previous = {w, h};
        aperture.stages[i] = previous;
      }
      result.patches.push_back({repair.id, repair.name, owner, read_panel(), access, uint8_t(condition), aperture});
    }
  }
  index_document(result.patches, source, "resolved repair");
  if (doc.imported && doc.imported->plating) {
    const auto& sheet = *doc.imported->plating;
    std::vector<plating_cutout> cutouts;
    // Проход внутри одного отсека (створка в нём самом) обшивки не режет. Вырез ложится на
    // наружную обшивку, если за проходом море или отсек вне корпуса, иначе — на переборку.
    for (const auto& door : result.passages) {
      if (door.a == door.b) continue;
      const bool hull = door.b == region::outside || !result.compartments[size_t(door.b)].in_hull;
      auto area = door.shutter();
      auto half = area.half;
      half.SetComponent(uint32_t(door.normal), .15f);
      area.half = half;
      cutouts.push_back({door.id, area, hull});
    }
    for (const auto& entry : result.patches) {
      if (!entry.aperture) continue;
      auto area = entry.aperture->inset;
      area.half.SetX(.15f);
      cutouts.push_back({entry.id, area, true});
    }
    result.plating = build_plating(skin, result.compartments, cutouts, sheet.step, source);
    for (const auto& doc_profile : sheet.profiles.value_or(std::vector<profile_document>{})) {
      const auto& p = doc_profile;
      const float step = sheet.step;
      const auto fail = [&](const std::string_view what, const float value, const std::string_view bound) {
        error{}("{}: impact profile '{}' {} {} must be {}", source, p.id, what, value, bound);
      };
      if (!(p.core >= 0 && p.core <= 4)) fail("core", p.core, "within [0, 4] m");
      if (!(p.wobble >= 0 && p.wobble <= .9f)) fail("wobble", p.wobble, "within [0, 0.9]");
      if (p.lobes < 1 || p.lobes > 12) fail("lobes", float(p.lobes), "within [1, 12]");
      const float stretch = p.stretch.value_or(0);
      if (!(stretch >= 0 && stretch <= 8)) fail("stretch", stretch, "within [0, 8] m");
      if (!(p.rim >= 0 && p.rim <= 2)) fail("rim", p.rim, "within [0, 2] m");
      if (p.rays > 32) fail("rays", float(p.rays), "at most 32");
      if (!(p.ray_length >= 0 && p.ray_length <= 6)) fail("ray_length", p.ray_length, "within [0, 6] m");
      if (p.rays > 0 && p.ray_length < step) fail("ray_length", p.ray_length, "at least one plating step for rays");
      if (!(p.follow >= 0 && p.follow <= 1)) fail("follow", p.follow, "within [0, 1]");
      if (p.core == 0 && stretch == 0 && p.rim == 0 && p.rays == 0) fail("core", p.core, "positive, or the profile damages nothing");
      result.profiles.push_back({p.id, p.name, p.core, p.wobble, stretch, p.rim, p.ray_length, p.follow, p.lobes, p.rays,
                                 p.outward.value_or(false)});
    }
    const auto profiles = index_document(result.profiles, source, "impact profile");
    for (const auto& hit : sheet.hits.value_or(std::vector<hit_document>{})) {
      const auto at = checked_vec(hit.at, source, "plating hit");
      plating_hit entry;
      entry.at = at;
      float reach = 0;
      if (hit.radius.has_value() == hit.profile.has_value())
        error{}("{}: plating hit at [{}, {}, {}] needs exactly one of radius and profile", source, hit.at[0], hit.at[1], hit.at[2]);
      if (hit.radius) {
        if (!(*hit.radius > 0 && *hit.radius <= 8)) error{}("{}: plating hit radius {} must be within (0, 8] m", source, *hit.radius);
        if (hit.seed || hit.direction) error{}("{}: plating hit radius {} takes no seed or direction", source, *hit.radius);
        entry.radius = reach = *hit.radius;
        entry.crack = hit.crack.value_or(false);
      } else {
        if (hit.crack) error{}("{}: plating hit with profile '{}' takes no crack flag", source, *hit.profile);
        entry.profile = resolve(profiles, *hit.profile, source, "impact profile");
        entry.seed = hit.seed.value_or(0);
        if (hit.direction) entry.direction = checked_vec(*hit.direction, source, "plating hit direction");
        reach = result.profiles[*entry.profile].extent();
      }
      bool touched = false;
      for (size_t i = 0; i < result.plating.size() && !touched; ++i) {
        touched = (result.plating.centre(tile(i)) - at).Length() <= reach;
      }
      if (!touched) error{}("{}: plating hit at [{}, {}, {}] touches no hull cell", source, hit.at[0], hit.at[1], hit.at[2]);
      result.hits.push_back(entry);
    }
  }
  if (doc.imported && doc.imported->casing) {
    const auto& item = *doc.imported->casing;
    if (item.nodes.empty()) error{}("{}: casing lists no nodes", source);
    std::vector<triangle> faces;
    std::vector<size_t> ends;
    for (const auto& node : item.nodes) {
      if (!doc.imported->plating) error{}("{}: casing '{}' needs the plating grid behind it", source, node);
      if (node == doc.imported->hull)
        error{}("{}: casing node '{}' is the hull itself; the casing is a separate skin outside it", source, node);
      if (std::ranges::any_of(result.appendages, [&](const appendage& part) { return part.node == node; }))
        error{}("{}: casing node '{}' is also listed as an appendage", source, node);
      if (std::ranges::count(item.nodes, node) > 1) error{}("{}: casing node '{}' is listed twice", source, node);
      const auto mesh = asset->mesh(node);
      faces.insert(faces.end(), mesh.begin(), mesh.end());
      ends.push_back(faces.size());
    }
    if (!(item.absorb >= 0 && item.absorb <= .95f))
      error{}("{}: casing absorb {} must be within [0, 0.95]", source, item.absorb);
    result.casing = read_casing(std::move(faces), item.nodes, ends, result.compartments, result.plating, source);
    result.casing->nodes = item.nodes;
    result.casing->paint = checked_paint(item.paint, source);
    result.casing->absorb = item.absorb;
  }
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
    if (!repairable && (equipment.initial_fault.value_or(false) || equipment.access_node || equipment.deck))
      error{}("{}: device '{}' does not support repair in PHY05", source, equipment.kind);
    if (equipment.room && !equipment.access_node && !equipment.deck)
      error{}("{}: device '{}' names room '{}' without a repair access node or deck", source, equipment.kind, *equipment.room);
    std::optional<repair_access> access;
    if (equipment.access_node || equipment.deck) {
      if (!equipment.room) error{}("{}: '{}' repair access needs a room", source, equipment.kind);
      access = read_access(equipment.kind, actual_region(*equipment.room), equipment.access_node, equipment.deck);
    }
    entry = boat::equipment{equipment.name, model, equipment.collision, equipment.initial_fault.value_or(false), access};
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

  {
    // Бары в TAVL, паскали внутри.
    constexpr float bar = 1e5f;
    const auto& crew = doc.crew;
    if (!(crew.bare_limit > 0 && crew.bare_limit <= 1000))
      error{}("{}: crew bare_limit {} bar must be within (0, 1000]", source, crew.bare_limit);
    result.bare_limit = crew.bare_limit * bar;
    for (const auto& item : crew.suits) {
      if (!(item.limit > crew.bare_limit && item.limit <= 1000))
        error{}("{}: suit '{}' limit {} bar must exceed the bare limit {} and stay within 1000", source, item.id, item.limit,
                crew.bare_limit);
      result.suits.push_back({item.id, item.name, item.limit * bar});
    }
    index_document(result.suits, source, "suit");
    if (!(crew.knockdown >= 50 && crew.knockdown <= 1e5f))
      error{}("{}: crew knockdown {} N must be within [50, 100000]", source, crew.knockdown);
    result.knockdown = crew.knockdown;
    const auto& w = crew.water;
    const auto within = [&](const std::string_view what, const float value, const float lo, const float hi) {
      if (!(value >= lo && value <= hi)) error{}("{}: crew water {} {} must be within [{}, {}]", source, what, value, lo, hi);
      return value;
    };
    result.handling = {within("surge_s", w.surge_s, 0, 30), within("dry_f", w.dry_f, 0, 1),
                       within("neck_f", w.neck_f, 0, 1), within("swimming_f", w.swimming_f, 0, 1),
                       within("open_sea_p", w.open_sea_p, 50, 100), within("grip_mps", w.grip_mps, 0, 3),
                       within("neck_m", w.neck_m, .5f, 1.7f), within("neck_mps", w.neck_mps, .1f, 3),
                       within("jet_fade_m", w.jet_fade_m, .1f, 100)};
  }

  build_fixtures(result, doc, source);
  return result;
}

boat_layout load_boat(const std::filesystem::path& tavl) {
  const auto text = devils_engine::file_io::read_text(tavl.string());
  if (!text) error{}("boat set '{}' cannot be read: {}", tavl.generic_string(), devils_engine::file_io::describe(text.error()));
  return parse_layout(*text, tavl.generic_string());
}

void print_layout_report(const boat_layout& layout) {
  {
    const auto size = layout.imported_shell->max - layout.imported_shell->min;
    std::cout << std::format("{} | Imported GLB {:.2f} × {:.2f} m | {} decks, {} rooms, {} passages\n",
      layout.name, size.GetZ(), size.GetX(), layout.decks.size(), layout.compartments.size(), layout.passages.size());
    for (const auto& room : layout.compartments) {
      std::cout << std::format("{} | {:.2f} m³\n", room.name, room.volume_at(room.top - room.floor));
    }
    for (const auto& deck : layout.decks) {
      std::cout << std::format("{} | {} room outlines\n", deck.name, deck.rooms.size());
    }
    const auto& grid = layout.plating;
    if (grid.size()) {
      float area = 0, smallest = 1e9f, largest = 0;
      std::vector<float> by_room(layout.compartments.size());
      size_t bulkhead = 0;
      for (size_t i = 0; i < grid.size(); ++i) {
        const float a = grid.area(tile(i));
        area += a;
        smallest = std::min(smallest, a);
        largest = std::max(largest, a);
        const auto& strip = grid.strip(tile(i));
        if (strip.outer == region::outside) by_room[size_t(strip.inner)] += a;
        else ++bulkhead;
      }
      std::cout << std::format("Plating | {} cells on {:.1f} m², step {:.3f} m, cell {:.4f}–{:.4f} m² | {} bulkhead cells\n",
        grid.size(), area, grid.step, smallest, largest, bulkhead);
      std::cout << std::format("Plating memory | {} strips, {} rows, {} seam pairs, {} chunks | grid {:.1f} KB, state {:.1f} KB\n",
        grid.strips.size(), grid.rows.size(), grid.seams.size(), grid.chunks, double(grid.bytes()) / 1024,
        double((grid.size() + 3) / 4) / 1024);
      if (!layout.panels.empty()) {
        float panel_area = 0, largest_panel = 0;
        for (const auto& sheet : layout.panels) {
          float a = 0;
          for (size_t i = 0; i < sheet.contour.size(); ++i) {
            const auto p = sheet.contour[i], q = sheet.contour[(i + 1) % sheet.contour.size()];
            a += p.GetX() * q.GetZ() - q.GetX() * p.GetZ();
          }
          panel_area += std::abs(a) / 2;
          largest_panel = std::max(largest_panel, std::abs(a) / 2);
        }
        std::cout << std::format("Decking | {} panels on {:.1f} m², largest {:.2f} m²\n", layout.panels.size(), panel_area, largest_panel);
      }
      for (size_t room = 0; room < by_room.size(); ++room) {
        std::cout << std::format("{} hull | {:.1f} m²\n", layout.compartments[room].name, by_room[room]);
      }
      if (layout.casing) {
        const auto& casing = *layout.casing;
        float casing_area = 0, behind = 0;
        for (const auto& f : casing.faces) casing_area += (f[1] - f[0]).Cross(f[2] - f[0]).Length() / 2;
        for (size_t i = 0; i < grid.size(); ++i) {
          if (casing.front[i] >= 0) behind += grid.area(tile(i));
        }
        std::vector<float> gaps;
        size_t outer = 0;
        for (size_t i = 0; i < grid.size(); ++i) {
          outer += grid.strip(tile(i)).outer == region::outside;
          if (casing.front[i] >= 0) gaps.push_back(casing.clearance[i]);
        }
        std::ranges::sort(gaps);
        const auto share = [&](const float p) { return gaps[std::min(gaps.size() - 1, size_t(p * float(gaps.size())))]; };
        std::cout << std::format("Casing | {} triangles on {:.1f} m² over {:.1f} m² of hull, {} of {} outer cells | gap {:.3f} min, "
          "{:.3f} median, {:.3f} at 90%, {:.3f} max | absorb {:.2f}\n", casing.faces.size(), casing_area, behind, gaps.size(), outer,
          gaps.front(), share(.5f), share(.9f), gaps.back(), casing.absorb);
      }
    }
  }
}

void check_layout(const boat_layout& layout) {
  // Лицо поста смотрит внутрь отсека: точка в 5 см перед серединой лица лежит в отсеке.
  for (const auto& post : layout.posts) {
    const auto normal = post.down.Cross(post.across);
    if (!(normal.Length() > 1e-6f)) error{}("boat '{}': post '{}' has a degenerate face", layout.name, post.id);
    const auto front = post.top_left + (post.across + post.down) * .5f + normal.Normalized() * .05f;
    if (size_t(layout.locate(front)) >= layout.compartments.size())
      error{}("boat '{}': post '{}' faces ({:.2f}, {:.2f}, {:.2f}), which is in no room", layout.name, post.id,
              front.GetX(), front.GetY(), front.GetZ());
  }
  // Грубая наружная форма покрывает корпус: мир не должен пропустить борт лодки в породу.
  if (layout.imported_shell) {
    auto low = Vec3::sReplicate(std::numeric_limits<float>::max()), high = -low;
    for (const auto p : layout.outer) {
      low = Vec3::sMin(low, p);
      high = Vec3::sMax(high, p);
    }
    constexpr float slack = .05f;
    const auto& shell = *layout.imported_shell;
    if (Vec3::sGreater(low, shell.min + Vec3::sReplicate(slack)).TestAnyXYZTrue() ||
        Vec3::sLess(high, shell.max - Vec3::sReplicate(slack)).TestAnyXYZTrue())
      error{}("boat '{}': the outer form ({:.2f}, {:.2f}, {:.2f})..({:.2f}, {:.2f}, {:.2f}) does not cover the hull "
              "({:.2f}, {:.2f}, {:.2f})..({:.2f}, {:.2f}, {:.2f})", layout.name, low.GetX(), low.GetY(), low.GetZ(), high.GetX(),
              high.GetY(), high.GetZ(), shell.min.GetX(), shell.min.GetY(), shell.min.GetZ(), shell.max.GetX(),
              shell.max.GetY(), shell.max.GetZ());
  }
  for (const auto& door : layout.passages) {
    if (door.a == door.b) continue;
    const auto centre = door.shutter().centre;
    auto offset = Vec3::sZero();
    offset.SetComponent(uint32_t(door.normal), .18f);
    const auto a = layout.locate(centre - offset);
    const auto b = layout.locate(centre + offset);
    if (!((a == door.a && b == door.b) || (a == door.b && b == door.a)))
      error{}("boat '{}': opening '{}' touches '{}' and '{}', expected '{}' and '{}'", layout.name, door.id,
              layout.region_name(a), layout.region_name(b), layout.region_name(door.a), layout.region_name(door.b));
  }
  for (const auto& hull : layout.patches) {
    const auto& aperture = hull.aperture;
    if (!aperture) continue;
    const auto centre = aperture->inset.centre;
    const Vec3 offset(aperture->inward_x * .18f, 0, 0);
    const auto interior = layout.locate(centre + offset);
    const auto exterior = layout.locate(centre - offset);
    if (interior != hull.owner || exterior != region::outside)
      error{}("boat '{}': damaged opening '{}' touches '{}' and '{}', expected '{}' and outside", layout.name, hull.id,
              layout.region_name(interior), layout.region_name(exterior), layout.region_name(hull.owner));
  }
  // Каждая ячейка обшивки разделяет ровно свои стороны: отсек внутри и отсек или море снаружи.
  const auto& grid = layout.plating;
  for (size_t i = 0; i < grid.size(); ++i) {
    const auto cell = tile(i);
    const auto& strip = grid.strip(cell);
    const auto centre = grid.centre(cell);
    const auto normal = grid.outward(cell);
    const auto interior = layout.locate(centre - normal * .04f);
    const auto exterior = layout.locate(centre + normal * .04f);
    const bool outer_ok = strip.outer == region::outside ? size_t(exterior) >= layout.compartments.size() : exterior == strip.outer;
    if (interior != strip.inner || !outer_ok)
      error{}("boat '{}': hull cell {} of '{}' at ({:.3f}, {:.3f}, {:.3f}) touches '{}' and '{}', expected '{}' and '{}'",
              layout.name, i, strip.name, centre.GetX(), centre.GetY(), centre.GetZ(), layout.region_name(interior),
              layout.region_name(exterior), layout.region_name(strip.inner), layout.region_name(strip.outer));
  }
}

}
