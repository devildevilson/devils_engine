#include "boat_hull.h"

#include <Jolt/Jolt.h>
#include <Jolt/Geometry/ClosestPoint.h>
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/CollisionDispatch.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/PhysicsSystem.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <unordered_map>

#include "devils_engine/kinesis/jolt/convert.h"
#include "devils_engine/utils/error.h"

namespace submarine_coop::boat {
namespace {

namespace kinesis = devils_engine::kinesis;
using devils_engine::utils::error;
using JPH::RVec3;

constexpr float pi = std::numbers::pi_v<float>;
// Шаг: идущий сам зашагивает на кромку до 0,45 м (высокая ступень, край настила над трюмом),
// присевший — до 0,25 м. Прыжок: 3,7 м/с вверх — около 0,7 м, на ящик или высокий уступ.
constexpr float step_up = .45f;
constexpr float low_step_up = .25f;
constexpr float jump_speed = 3.7f;
constexpr float standing_height = 1.76f;
constexpr float crouch_height = .99f;
// Камера догоняет глаз после смены тела (встал, присел) за эту постоянную времени.
constexpr float eye_settle = .12f;
constexpr float walking_speed = 3.0f;
constexpr float crouched_speed = 1.55f;
constexpr float ladder_speed = 1.65f;
// Тело кожуха собирает столько треугольников подряд: разрыв пересобирает только свои куски.
constexpr size_t casing_chunk = 256;
// Отрезанный кусок обшивки ищется заливкой не дальше стольких ячеек: больше — это сам корпус.
constexpr size_t piece_limit = 4096;
// Проём повреждения собирается не больше чем из стольких плит (`damage_aperture::solid`).
constexpr uint32_t aperture_plates = 4;
// Тела мира сверх конструкции: внутренние тела экипажа, ящики, предметы, звенья куклы.
constexpr uint32_t loose_bodies = 64;
constexpr float reach = 2.35f;

constexpr kinesis::layer interior_layers[] = {{"fixture", 0}, {"cargo", 1}, {"actor", 1}};
constexpr kinesis::layer_pair interior_collisions[] = {
  {fixture_layer, cargo_layer}, {cargo_layer, cargo_layer}, {fixture_layer, actor_layer}, {cargo_layer, actor_layer}};

uint64_t mix(uint64_t x) {
  x += 0x9e3779b97f4a7c15ull;
  x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
  x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
  return x ^ (x >> 31);
}

// Детерминированная доля [0, 1) от seed и целых ключей (как в PHY05).
float unit(const uint32_t seed, const uint64_t a, const uint64_t b = 0, const uint64_t c = 0) {
  const auto h = mix(mix(mix(uint64_t(seed) ^ 0x5048593035ull) ^ a) ^ (b * 0x100000001b3ull)) ^ c;
  return float(mix(h) >> 40) / float(uint64_t(1) << 24);
}

uint32_t casing_pieces(const boat_layout& layout) {
  const size_t faces = layout.casing ? layout.casing->faces.size() : 0;
  return uint32_t((faces + casing_chunk - 1) / casing_chunk);
}

kinesis::shape_ref capsule(const float height) {
  const float half_height = height / 2;
  return kinesis::capsule_at_feet(crew_radius, half_height - crew_radius, half_height);
}

}

uint32_t structure_bodies(const boat_layout& layout) {
  const auto devices = uint32_t(std::ranges::count_if(layout.devices, [](const auto& item) { return item && item->collision; }));
  return 2 + uint32_t(layout.fixtures.size()) + devices + uint32_t(layout.passages.size()) +
         aperture_plates * uint32_t(layout.patches.size()) + layout.plating.chunks + casing_pieces(layout) +
         uint32_t(layout.panels.size());
}

kinesis::world_desc interior_world(const boat_layout& layout, const std::string_view name) {
  const uint32_t bodies = structure_bodies(layout) + loose_bodies;
  return {name, interior_layers, 2, interior_collisions, {bodies, 0, 4096, 4096}, std::nullopt};
}

plating cell_state(const hull_plating& plates, const tile which) {
  const auto i = uint32_t(which);
  return plating((plates.cells[i >> 2] >> ((i & 3) * 2)) & 3);
}

struct hull_bodies::state {
  enum class kind : uint8_t { other, decking, chunk, casing, sheet };

  // Листы настила — решётка: по ним ходят, а инструмент по обшивке проходит насквозь, как и сквозь палубу-настил.
  class through_decking final : public JPH::BodyFilter {
  public:
    explicit through_decking(const state& owner) : owner(owner) {}
    bool ShouldCollide(const JPH::BodyID& body) const override {
      const auto what = owner.kind_of(body);
      return what != kind::decking && what != kind::sheet;
    }
    bool ShouldCollideLocked(const JPH::Body& body) const override { return ShouldCollide(body.GetID()); }

  private:
    const state& owner;
  };

  // Взгляд экипажа не упирается в тела самого экипажа.
  class not_crew final : public JPH::ObjectLayerFilter {
  public:
    bool ShouldCollide(const JPH::ObjectLayer layer) const override { return layer != actor_layer; }
  };

  const boat_layout& layout;
  kinesis::world& space;
  JPH::PhysicsSystem& physics;
  kinesis::body_registry& registry;
  std::vector<kinesis::body_handle> fixed;
  kinesis::body_handle decking;
  std::vector<kinesis::body_handle> shutters;
  std::vector<std::vector<kinesis::body_handle>> apertures;
  std::vector<kinesis::body_handle> chunks;
  std::vector<kinesis::body_handle> casing_bodies;
  std::vector<kinesis::body_handle> sheets;
  // Род и номер тела конструкции по индексу тела Jolt: фильтры лучей и прицел узнают настил и куски по нему.
  std::vector<kind> kinds;
  std::vector<uint32_t> indices;
  mutable std::vector<tile> scratch;

  state(const boat_layout& layout, kinesis::world& space, kinesis::body_registry& registry)
      : layout(layout), space(space), physics(space.system()), registry(registry), shutters(layout.passages.size()),
        apertures(layout.patches.size()), chunks(layout.plating.chunks), casing_bodies(casing_pieces(layout)),
        sheets(layout.panels.size()), kinds(physics.GetMaxBodies(), kind::other), indices(physics.GetMaxBodies(), 0) {}

  ~state() {
    for (auto& body : fixed) release(body);
    release(decking);
    for (auto& body : shutters) release(body);
    for (auto& cover : apertures) {
      for (auto& body : cover) release(body);
    }
    for (auto& body : chunks) release(body);
    for (auto& body : casing_bodies) release(body);
    for (auto& body : sheets) release(body);
  }

  kind kind_of(const JPH::BodyID body) const {
    const auto i = body.GetIndex();
    return i < kinds.size() ? kinds[i] : kind::other;
  }

  JPH::BodyID jolt(const kinesis::body_handle handle) const { return kinesis::jolt::to_jolt(registry.id(handle)); }

  // Тело встаёт в очередь реестра и сразу публикуется: конструкция меняется между шагами.
  kinesis::body_handle admit(const JPH::Shape* shape, const kind what, const uint32_t index, const float friction,
                             const Vec3 position = Vec3::sZero(), const Quat rotation = Quat::sIdentity()) {
    kinesis::body_desc desc;
    desc.shape = shape;
    desc.position = kinesis::jolt::to_glm(position);
    desc.rotation = kinesis::jolt::to_glm(rotation);
    desc.friction = friction;
    desc.layer = fixture_layer;
    desc.kind = kinesis::motion::fixed;
    const auto admitted = registry.queue(desc);
    const auto status = admitted.status == kinesis::body_status::ok ? registry.publish() : admitted.status;
    if (status != kinesis::body_status::ok)
      error{}("submarine_coop boat '{}': no body place for structure kind {} #{} among {} places of the registry "
              "(status {})", layout.name, int(what), index, registry.capacity(), int(status));
    const auto body = jolt(admitted.handle);
    kinds[body.GetIndex()] = what;
    indices[body.GetIndex()] = index;
    return admitted.handle;
  }

  void release(kinesis::body_handle& handle) {
    if (!handle) return;
    const auto body = jolt(handle);
    if (!body.IsInvalid()) kinds[body.GetIndex()] = kind::other;
    if (registry.remove(handle) != kinesis::body_status::ok)
      error{}("submarine_coop boat '{}': a structure body has no place in the registry to remove", layout.name);
    handle = {};
  }

  kinesis::body_handle add(const box& shape, const uint32_t index) {
    const JPH::RefConst<JPH::Shape> made = new JPH::BoxShape(shape.half, .020f);
    return admit(made.GetPtr(), kind::other, index, .52f, shape.centre, shape.rotation);
  }

  kinesis::body_handle mesh(const JPH::TriangleList& triangles, const kind what, const uint32_t index,
                            const bool per_triangle, const std::string_view name) {
    JPH::MeshShapeSettings settings(triangles);
    settings.mPerTriangleUserData = per_triangle;
    const auto shape = settings.Create();
    if (shape.HasError())
      error{}("submarine_coop boat '{}': {} #{} collision failed: {}", layout.name, name, index, shape.GetError().c_str());
    return admit(shape.Get().GetPtr(), what, index, .2f);
  }

  // Точное пересечение формы с экипажем и свободными телами.
  bool occupied(const JPH::Shape* plate, const JPH::Mat44 plate_transform, const occupants& around) const {
    JPH::CollideShapeSettings settings;
    settings.mMaxSeparationDistance = .015f;
    const auto touches = [&](const JPH::Shape* other, const JPH::Mat44 transform) {
      JPH::AnyHitCollisionCollector<JPH::CollideShapeCollector> hit;
      JPH::CollisionDispatch::sCollideShapeVsShape(plate, other, Vec3::sOne(), Vec3::sOne(), plate_transform, transform,
        JPH::SubShapeIDCreator(), JPH::SubShapeIDCreator(), settings, hit);
      return hit.HadHit();
    };
    for (const auto* member : around.crew) {
      if (member == nullptr || !*member) continue;
      const auto& actor = member->controller();
      const auto* shape = actor.GetShape();
      const auto turn = actor.GetRotation();
      if (touches(shape, JPH::Mat44::sRotationTranslation(turn, Vec3(actor.GetPosition()) + turn * shape->GetCenterOfMass())))
        return true;
    }
    const auto& bodies = physics.GetBodyInterface();
    for (const auto handle : around.loose) {
      const auto body = jolt(handle);
      if (body.IsInvalid()) continue;
      if (touches(bodies.GetShape(body).GetPtr(), JPH::Mat44(bodies.GetCenterOfMassTransform(body)))) return true;
    }
    return false;
  }

  bool occupied(const box& shape, const occupants& around) const {
    const JPH::RefConst<JPH::Shape> plate = new JPH::BoxShape(shape.half, 0);
    return occupied(plate.GetPtr(), JPH::Mat44::sRotationTranslation(shape.rotation, shape.centre), around);
  }

  static void put(hull_plating& plates, const tile which, const plating value) {
    const auto i = uint32_t(which);
    auto& packed = plates.cells[i >> 2];
    const int shift = int(i & 3) * 2;
    packed = uint8_t((packed & ~(3 << shift)) | (int(value) << shift));
  }

  JPH::RefConst<JPH::Shape> sheet_shape(const size_t i, const bool raised) const {
    const auto points = layout.panels[i].points(raised);
    JPH::Array<Vec3> hull(points.data(), points.data() + points.size());
    const auto shape = JPH::ConvexHullShapeSettings(hull, .004f).Create();
    if (shape.HasError()) error{}("submarine_coop boat '{}': deck sheet {} collision failed: {}", layout.name, i, shape.GetError().c_str());
    return shape.Get();
  }

  void place_sheet(const hull_view& view, const size_t i) {
    release(sheets[i]);
    const auto now = view.sheets.state[i];
    if (now == panel_state::torn) return;
    sheets[i] = admit(sheet_shape(i, now == panel_state::raised).GetPtr(), kind::sheet, uint32_t(i), .6f);
  }

  void replace_aperture(const size_t i, const std::span<const box> plates) {
    for (auto& body : apertures[i]) release(body);
    apertures[i].clear();
    if (plates.size() > aperture_plates)
      error{}("submarine_coop boat '{}': damaged aperture of '{}' has {} plates, the structure keeps {}", layout.name,
              layout.patches[i].id, plates.size(), aperture_plates);
    for (const auto& plate : plates) apertures[i].push_back(add(plate, uint32_t(i)));
  }

  // Кусок коллизии: двусторонние треугольники целых, заваренных и треснувших ячеек (симуляция Jolt не видит обратных
  // сторон). В данных треугольника — номер первой ячейки прогона.
  void rebuild_chunk(const hull_view& view, const uint32_t chunk) {
    release(chunks[chunk]);
    layout.plating.chunk_cells(chunk, scratch);
    JPH::TriangleList triangles;
    const auto emit = [&](const tile first, const tile last) {
      const auto a = layout.plating.corners(first), b = layout.plating.corners(last);
      const std::array k{a[0], b[1], b[2], a[3]};
      for (const auto& [i, j, l] : {std::array{0, 1, 2}, std::array{0, 2, 3}}) {
        if ((k[size_t(j)] - k[size_t(i)]).Cross(k[size_t(l)] - k[size_t(i)]).LengthSq() < 1e-10f) continue;
        triangles.emplace_back(k[size_t(i)], k[size_t(j)], k[size_t(l)], 0, uint32_t(first));
        triangles.emplace_back(k[size_t(i)], k[size_t(l)], k[size_t(j)], 0, uint32_t(first));
      }
    };
    // Подряд идущие недырявые ячейки ряда — один четырёхугольник: рельсы ряда прямые.
    std::optional<tile> run_first, run_last;
    for (const auto cell : scratch) {
      const bool solid = cell_state(view.plating, cell) != plating::holed;
      const bool continues = run_last && uint32_t(cell) == uint32_t(*run_last) + 1 &&
                             layout.plating.place(cell).row == layout.plating.place(*run_last).row &&
                             layout.plating.place(cell).strip == layout.plating.place(*run_last).strip;
      if (run_first && (!solid || !continues)) {
        emit(*run_first, *run_last);
        run_first.reset();
      }
      if (!solid) {
        run_last.reset();
        continue;
      }
      if (!run_first) run_first = cell;
      run_last = cell;
    }
    if (run_first) emit(*run_first, *run_last);
    if (triangles.empty()) return;
    chunks[chunk] = mesh(triangles, kind::chunk, chunk, true, "hull chunk");
  }

  void rebuild_casing(const hull_view& view, const size_t chunk) {
    release(casing_bodies[chunk]);
    JPH::TriangleList triangles;
    const auto& faces = layout.casing->faces;
    for (size_t i = chunk * casing_chunk; i < std::min(faces.size(), (chunk + 1) * casing_chunk); ++i) {
      if (!view.casing.faces[i]) continue;
      const auto& [a, b, c] = faces[i];
      triangles.emplace_back(a, b, c, 0, uint32_t(i));
      triangles.emplace_back(a, c, b, 0, uint32_t(i));
    }
    if (triangles.empty()) return;
    casing_bodies[chunk] = mesh(triangles, kind::casing, uint32_t(chunk), false, "casing chunk");
  }

  // Удар снаружи по кожуху (из PHY05): досягаемые ячейки обшивки под целым кожухом до удара — доля, которую кожух
  // берёт на себя; сам он в досягаемости рвётся. Множитель размеров удара по обшивке — `1 − absorb · доля`. Начальные
  // удары комплекта (`built` = false) описывают уже итог по обшивке: кожух над ними только рвётся.
  float shield(const hull_view& view, const Vec3 at, const float radius, const Vec3 run, const float half, const bool built) {
    if (!layout.casing) return 1;
    const auto& cover = *layout.casing;
    const auto& grid = layout.plating;
    auto& casing = view.casing.faces;
    const int samples = half > 0 ? int(std::ceil(2 * half / (grid.step / 2))) : 0;
    const auto distance = [&](const Vec3 p) {
      float best = std::numeric_limits<float>::max();
      for (int k = 0; k <= samples; ++k) {
        const auto point = at + run * (samples ? -half + 2 * half * float(k) / float(samples) : 0.0f);
        best = std::min(best, (p - point).Length());
      }
      return best;
    };
    std::vector<uint8_t> torn(casing.size());
    size_t reached = 0, covered = 0;
    std::optional<tile> nearest;
    float closest = std::numeric_limits<float>::max();
    for (size_t i = 0; i < grid.size(); ++i) {
      const auto cell = tile(i);
      if (grid.strip(cell).outer != region::outside) continue;
      const float d = distance(grid.centre(cell));
      if (d < closest) {
        closest = d;
        nearest = cell;
      }
      if (d > radius) continue;
      ++reached;
      const auto face = cover.front[i];
      if (face < 0) continue;
      covered += casing[size_t(face)];
      torn[size_t(face)] = 1;
    }
    if (reached == 0 && nearest && closest <= radius + grid.step) {
      reached = 1;
      const auto face = cover.front[size_t(*nearest)];
      if (face >= 0) {
        covered = casing[size_t(face)];
        torn[size_t(face)] = 1;
      }
    }
    const float local = nearest ? cover.clearance[size_t(*nearest)] : 0.0f;
    const float sphere = std::sqrt(radius * radius + local * local);
    for (size_t i = 0; i < cover.faces.size(); ++i) {
      const auto& f = cover.faces[i];
      const float size = std::max({(f[1] - f[0]).Length(), (f[2] - f[1]).Length(), (f[0] - f[2]).Length()});
      if (distance(f[0]) > sphere + size) continue;
      for (int k = 0; k <= samples && !torn[i]; ++k) {
        const auto point = at + run * (samples ? -half + 2 * half * float(k) / float(samples) : 0.0f);
        uint32_t set = 0;
        const auto near = JPH::ClosestPoint::GetClosestPointOnTriangle(f[0] - point, f[1] - point, f[2] - point, set);
        if (near.Length() <= sphere) torn[i] = 1;
      }
    }
    std::vector<size_t> touched;
    for (size_t i = 0; i < casing.size(); ++i) {
      if (!torn[i] || !casing[i]) continue;
      casing[i] = 0;
      touched.push_back(i / casing_chunk);
    }
    if (built) {
      touched.erase(std::unique(touched.begin(), touched.end()), touched.end());
      for (const auto chunk : touched) rebuild_casing(view, chunk);
    }
    if (!built || reached == 0) return 1;
    return 1 - cover.absorb * float(covered) / float(reached);
  }

  // Плита грани кожуха для проверки занятости: 1 см толщины.
  box casing_plate(const size_t face) const {
    const auto& f = layout.casing->faces[face];
    const auto normal = (f[1] - f[0]).Cross(f[2] - f[0]).Normalized();
    const auto along = (f[1] - f[0]).Normalized();
    const auto across = normal.Cross(along);
    const auto centre = (f[0] + f[1] + f[2]) / 3;
    float half_along = 0, half_across = 0;
    for (const auto p : f) {
      half_along = std::max(half_along, std::abs((p - centre).Dot(along)));
      half_across = std::max(half_across, std::abs((p - centre).Dot(across)));
    }
    const auto rotation = JPH::Mat44(JPH::Vec4(along, 0), JPH::Vec4(across, 0), JPH::Vec4(normal, 0), JPH::Vec4(0, 0, 0, 1)).GetQuaternion();
    return {centre, {half_along, half_across, .005f}, 0, rotation.Normalized()};
  }

  // Сварка ячейки изнутри восстанавливает и кожух перед ней — если на его месте никого нет.
  bool mend_casing(const hull_view& view, const tile which, const occupants& around) {
    if (!layout.casing) return false;
    const auto face = layout.casing->front[size_t(which)];
    if (face < 0 || view.casing.faces[size_t(face)] || occupied(casing_plate(size_t(face)), around)) return false;
    view.casing.faces[size_t(face)] = 1;
    rebuild_casing(view, size_t(face) / casing_chunk);
    return true;
  }

  // Плита ячейки для проверки занятости: прямоугольник по большим сторонам и 1 см толщины.
  box cell_plate(const tile which) const {
    const auto k = layout.plating.corners(which);
    const auto normal = layout.plating.outward(which);
    auto along = (k[1] - k[0]) + (k[2] - k[3]);
    along = (along - normal * along.Dot(normal)).NormalizedOr(normal.GetNormalizedPerpendicular());
    const auto across = normal.Cross(along);
    float half_along = 0, half_across = 0;
    const auto centre = layout.plating.centre(which);
    for (const auto p : k) {
      half_along = std::max(half_along, std::abs((p - centre).Dot(along)));
      half_across = std::max(half_across, std::abs((p - centre).Dot(across)));
    }
    const auto rotation = JPH::Mat44(JPH::Vec4(along, 0), JPH::Vec4(across, 0), JPH::Vec4(normal, 0), JPH::Vec4(0, 0, 0, 1)).GetQuaternion();
    return {centre, {std::max(half_along, .005f), std::max(half_across, .005f), .005f}, 0, rotation.Normalized()};
  }

  // Новые состояния ячеек одним шагом: закрыть дыру нельзя поверх экипажа или предмета.
  bool change(const hull_view& view, const std::span<const std::pair<tile, plating>> updates, const occupants* around) {
    if (around != nullptr) {
      for (const auto& [cell, next] : updates) {
        if (cell_state(view.plating, cell) == plating::holed && next != plating::holed && occupied(cell_plate(cell), *around))
          return false;
      }
    }
    std::vector<uint32_t> touched;
    for (const auto& [cell, next] : updates) {
      const auto now = cell_state(view.plating, cell);
      if (now == next) continue;
      put(view.plating, cell, next);
      if ((now != plating::holed) != (next != plating::holed)) touched.push_back(layout.plating.chunk(cell));
    }
    std::ranges::sort(touched);
    touched.erase(std::unique(touched.begin(), touched.end()), touched.end());
    for (const auto chunk : touched) rebuild_chunk(view, chunk);
    return true;
  }

  // Удар: дыра в радиусе, трещины ещё на полтора шага вокруг. При постройке куски ещё не собраны.
  void stamp(const hull_view& view, const Vec3 at, const float given, const bool crack_only, const bool built) {
    std::vector<std::pair<tile, plating>> updates;
    const float radius = given * shield(view, at, given, Vec3::sZero(), 0, built);
    const float rim = crack_only ? radius : radius + 1.5f * layout.plating.step;
    for (size_t i = 0; i < layout.plating.size(); ++i) {
      const auto cell = tile(i);
      const float distance = (layout.plating.centre(cell) - at).Length();
      if (distance <= radius && !crack_only) updates.push_back({cell, plating::holed});
      else if (distance <= rim && cell_state(view.plating, cell) != plating::holed) updates.push_back({cell, plating::cracked});
    }
    if (built) {
      change(view, updates, nullptr);
      return;
    }
    for (const auto& [cell, next] : updates) put(view.plating, cell, next);
  }

  // Удар профилем (из PHY05): ядро с неровным краем, пояс трещин, лучи трещин вдоль шпангоутов и стрингеров. Всё
  // выводится из точки, профиля, seed и целых номеров ячеек.
  void stamp_profile(const hull_view& view, const plating_hit& hit, const bool built) {
    auto p = layout.profiles[*hit.profile];
    const auto& grid = layout.plating;
    const float step = grid.step;
    const float extent = p.extent();
    const uint32_t seed = hit.seed;
    struct near_cell {
      tile cell;
      Vec3 centre;
    };
    std::vector<near_cell> near;
    std::optional<tile> nearest;
    float best = std::numeric_limits<float>::max();
    for (size_t i = 0; i < grid.size(); ++i) {
      const auto centre = grid.centre(tile(i));
      const float distance = (centre - hit.at).Length();
      if (distance > extent + step) continue;
      near.push_back({tile(i), centre});
      if (distance < best) {
        best = distance;
        nearest = tile(i);
      }
    }
    if (!nearest) return;
    // Касательная рамка: e2 — вдоль лодки (стрингеры), e1 — по кольцу (шпангоуты). На переборке вдоль идёт вертикаль.
    const auto normal = grid.outward(*nearest);
    const auto tangent = [&](const Vec3 v, const Vec3 n) { return v - n * v.Dot(n); };
    auto e2 = tangent(Vec3::sAxisZ(), normal);
    if (e2.Length() < .3f) e2 = tangent(Vec3::sAxisY(), normal);
    e2 = e2.Normalized();
    const auto e1 = normal.Cross(e2).Normalized();
    auto run = tangent(hit.direction, normal);
    run = run.Length() > 1e-3f ? run.Normalized() : e2;
    const auto side = normal.Cross(run).Normalized();
    // Кожух берёт на себя часть удара снаружи; взрыв изнутри (`outward`) до кожуха не доходит.
    if (!p.outward) {
      const float scale = shield(view, hit.at, std::max(p.core * (1 + p.wobble), step), run, p.stretch / 2, built);
      p.core *= scale;
      p.rim *= scale;
      p.ray_length *= scale;
    }
    const float half = p.stretch / 2;
    std::array<float, 12> amplitude{}, phase{};
    for (uint32_t k = 0; k < p.lobes; ++k) {
      amplitude[k] = (2 * unit(seed, 1, k) - 1) / std::pow(float(k + 1), .6f);
      phase[k] = 2 * pi * unit(seed, 2, k);
    }
    const auto harmonics = [&](const float angle) {
      float sum = 0;
      for (uint32_t k = 0; k < p.lobes; ++k) sum += amplitude[k] * std::cos(float(k + 1) * angle + phase[k]);
      return sum;
    };
    float span = 0;
    for (int k = 0; k < 128; ++k) span = std::max(span, std::abs(harmonics(2 * pi * float(k) / 128)));
    const auto outline = [&](const float angle, const float travel) {
      return p.core * (1 + p.wobble * (span > 0 ? harmonics(angle + travel) / span : 0.0f));
    };
    std::unordered_map<uint32_t, plating> next;
    const auto mark = [&](const tile cell, const plating value) {
      const auto it = next.find(uint32_t(cell));
      if (it != next.end()) {
        if (value == plating::holed) it->second = value;
        return;
      }
      const auto now = cell_state(view.plating, cell);
      if (now == plating::holed || now == value) return;
      next.emplace(uint32_t(cell), value);
    };
    const float scale = std::max(p.core, step);
    for (const auto& [cell, centre] : near) {
      const auto rel = centre - hit.at;
      const float travel = std::clamp(rel.Dot(run), -half, half);
      const auto offset = rel - run * travel;
      const float r = offset.Length();
      const float angle = std::atan2(offset.Dot(run), offset.Dot(side));
      const float edge = outline(angle, travel / scale);
      const float jitter = (unit(seed, 3, uint32_t(cell)) - .5f) * .9f * step;
      if (r + jitter < edge) mark(cell, plating::holed);
      else if (r + jitter < edge + p.rim) mark(cell, plating::cracked);
    }
    std::vector<tile> around;
    for (uint32_t i = 0; i < p.rays; ++i) {
      const float angle = 2 * pi * (float(i) + .8f * unit(seed, 4, i)) / float(p.rays);
      auto heading = e1 * std::cos(angle) + e2 * std::sin(angle);
      if (unit(seed, 6, i) < p.follow) {
        const auto snap = std::abs(heading.Dot(e1)) > std::abs(heading.Dot(e2)) ? e1 * heading.Dot(e1) : e2 * heading.Dot(e2);
        heading = snap.Normalized();
      }
      const auto base = hit.at + run * (half * (2 * unit(seed, 5, i) - 1));
      const auto offset_angle = std::atan2(heading.Dot(run), heading.Dot(side));
      const auto start = base + heading * (outline(offset_angle, 0) + p.rim);
      auto current = std::ranges::min(near, {}, [&](const near_cell& c) { return (c.centre - start).LengthSq(); }).cell;
      const int steps = int(std::round(p.ray_length / step * (.6f + .8f * unit(seed, 7, i))));
      for (int k = 0; k < steps; ++k) {
        mark(current, plating::cracked);
        const auto here = grid.centre(current);
        const auto local = grid.outward(current);
        auto along = tangent(heading, local);
        if (along.Length() < 1e-3f) break;
        along = along.Normalized();
        grid.neighbours(current, around);
        std::optional<tile> chosen;
        float score = 0;
        for (const auto other : around) {
          const auto towards = (grid.centre(other) - here).NormalizedOr(Vec3::sZero());
          const float forward = towards.Dot(along);
          if (forward <= .2f) continue;
          const float value = forward + (unit(seed, 8, i, uint64_t(k) * 64 + uint32_t(other) % 64) - .5f) * (1 - p.follow) * .9f;
          if (!chosen || value > score) {
            chosen = other;
            score = value;
          }
        }
        if (!chosen) break;
        current = *chosen;
        if (unit(seed, 6, i) >= p.follow) {
          const float turn = (unit(seed, 9, i, uint64_t(k)) - .5f) * .7f;
          const auto lateral = local.Cross(along);
          heading = (along * std::cos(turn) + lateral * std::sin(turn)).Normalized();
        } else {
          heading = along;
        }
      }
    }
    std::vector<std::pair<tile, plating>> updates;
    updates.reserve(next.size());
    for (const auto& [cell, value] : next) updates.push_back({tile(cell), value});
    std::ranges::sort(updates, {}, [](const auto& entry) { return uint32_t(entry.first); });
    if (built) {
      change(view, updates, nullptr);
      return;
    }
    for (const auto& [cell, value] : updates) put(view.plating, cell, value);
  }

  void build(const hull_view& view) {
    const auto& grid = layout.plating;
    view.plating.cells.assign((grid.size() + 3) / 4, 0);
    view.casing.faces.assign(layout.casing ? layout.casing->faces.size() : 0, 1);
    view.patches.stages.resize(layout.patches.size());
    for (size_t i = 0; i < layout.patches.size(); ++i) view.patches.stages[i] = layout.patches[i].initial_damage;
    view.openings.open.resize(layout.passages.size());
    for (size_t i = 0; i < layout.passages.size(); ++i) view.openings.open[i] = layout.passages[i].open_at_start;
    view.sheets.state.assign(layout.panels.size(), panel_state::laid);

    JPH::TriangleList triangles;
    const auto collide = [&](const shell_face& face) {
      for (const auto indices : {std::array{0, 1, 2}, std::array{0, 2, 3}}) {
        const auto a = face[indices[0]], b = face[indices[1]], c = face[indices[2]];
        // Второй треугольник у граней-треугольников {a, b, c, c} вырожден.
        if ((b - a).Cross(c - a).LengthSq() > 1e-12f) triangles.emplace_back(a, b, c);
      }
    };
    // Выносные части — отдельное тело: инструмент сквозь них не бьёт, в отличие от настила.
    for (const auto& part : layout.appendages) {
      if (part.collision) std::ranges::for_each(part.faces, collide);
    }
    if (!triangles.empty()) {
      fixed.push_back(mesh(triangles, kind::other, 0, false, "hull appendages"));
      triangles.clear();
    }
    for (const auto& face : layout.shell) collide(face);
    if (!triangles.empty()) decking = mesh(triangles, kind::decking, 0, false, "pressure hull and decking");
    for (size_t i = 0; i < layout.fixtures.size(); ++i) fixed.push_back(add(layout.fixtures[i], uint32_t(i)));
    for (size_t i = 0; i < layout.devices.size(); ++i) {
      const auto& item = layout.devices[i];
      if (item && item->collision) fixed.push_back(add(item->model, uint32_t(i)));
    }
    for (size_t i = 0; i < layout.passages.size(); ++i) {
      if (!view.openings.open[i]) shutters[i] = add(layout.passages[i].shutter(), uint32_t(i));
    }
    for (size_t i = 0; i < layout.patches.size(); ++i) {
      if (const auto& aperture = layout.patches[i].aperture) replace_aperture(i, aperture->solid(view.patches.stages[i]));
    }
    for (const auto& hit : layout.hits) {
      if (hit.profile) stamp_profile(view, hit, false);
      else stamp(view, hit.at, hit.radius, hit.crack, false);
    }
    for (uint32_t chunk = 0; chunk < grid.chunks; ++chunk) rebuild_chunk(view, chunk);
    for (size_t chunk = 0; chunk < casing_bodies.size(); ++chunk) rebuild_casing(view, chunk);
    for (size_t i = 0; i < layout.panels.size(); ++i) place_sheet(view, i);
  }
};

hull_bodies::hull_bodies(const boat_layout& layout, kinesis::world& space, kinesis::body_registry& registry, const hull_view& view)
    : layout_(layout), state_(std::make_unique<state>(layout, space, registry)) {
  state_->build(view);
}

hull_bodies::~hull_bodies() = default;

// Резак: ячейка становится дырой. Если разрез отделил кусок обшивки от остального корпуса, кусок выпадает целиком.
// Кусок — связная область недырявых ячеек меньше `piece_limit`.
bool hull_bodies::cut(const hull_view& view, const tile which) {
  if (cell_state(view.plating, which) == plating::holed) return false;
  std::vector<std::pair<tile, plating>> updates{{which, plating::holed}};
  const auto& grid = layout_.plating;
  std::vector<tile> start, queue, around;
  std::unordered_map<uint32_t, bool> seen; // ячейка → принадлежит корпусу
  seen[uint32_t(which)] = false;
  grid.neighbours(which, start);
  for (const auto first : start) {
    if (cell_state(view.plating, first) == plating::holed || seen.contains(uint32_t(first))) continue;
    std::vector<tile> piece{first};
    queue.assign(1, first);
    seen[uint32_t(first)] = false;
    bool anchored = false;
    while (!queue.empty() && !anchored) {
      const auto cell = queue.back();
      queue.pop_back();
      grid.neighbours(cell, around);
      for (const auto other : around) {
        if (cell_state(view.plating, other) == plating::holed) continue;
        const auto found = seen.find(uint32_t(other));
        if (found != seen.end()) {
          anchored = found->second;
          if (anchored) break;
          continue;
        }
        seen[uint32_t(other)] = false;
        piece.push_back(other);
        queue.push_back(other);
        if (piece.size() >= piece_limit) {
          anchored = true;
          break;
        }
      }
    }
    if (anchored) {
      for (const auto cell : piece) seen[uint32_t(cell)] = true;
      continue;
    }
    for (const auto cell : piece) updates.push_back({cell, plating::holed});
  }
  return state_->change(view, updates, nullptr);
}

// Сварка изнутри: трещину и дыру с держащим соседом — швом, и кожух перед ячейкой заодно. У целой ячейки под сорванным
// кожухом сварка восстанавливает только кожух.
bool hull_bodies::weld(const hull_view& view, const tile which, const occupants& around) {
  const auto now = cell_state(view.plating, which);
  if (now == plating::cracked) {
    state_->change(view, std::array{std::pair{which, plating::welded}}, nullptr);
    state_->mend_casing(view, which, around);
    return true;
  }
  if (now != plating::holed) return state_->mend_casing(view, which, around);
  layout_.plating.neighbours(which, state_->scratch);
  // Шов кладётся от края: нужна соседняя ячейка, которая держит.
  if (std::ranges::none_of(state_->scratch, [&](const tile other) { return cell_state(view.plating, other) != plating::holed; }))
    return false;
  if (!state_->change(view, std::array{std::pair{which, plating::welded}}, &around)) return false;
  state_->mend_casing(view, which, around);
  return true;
}

bool hull_bodies::damage_cell(const hull_view& view, const tile which) {
  const auto now = cell_state(view.plating, which);
  if (now == plating::holed) return false;
  return state_->change(view, std::array{std::pair{which, now == plating::cracked ? plating::holed : plating::cracked}}, nullptr);
}

bool hull_bodies::toggle_opening(const hull_view& view, const passage which, const occupants& around,
                                 const lock_conditions& lock) {
  const size_t i = size_t(which);
  const auto& portal = layout_.passages[i];
  if (!view.openings.open[i]) {
    if (portal.interlock && view.openings.open[size_t(*portal.interlock)]) return false;
    const auto level = [&](const region room) {
      return size_t(room) < lock.levels.size() ? lock.levels[size_t(room)] : 0.0f;
    };
    if (portal.require_dry && level(*portal.require_dry) > lock.tolerance) return false;
    if (portal.require_filled) {
      const auto room = size_t(*portal.require_filled);
      if (!lock.filling || room >= lock.fill_goals.size() || level(*portal.require_filled) < lock.fill_goals[room] - lock.tolerance)
        return false;
    }
    if ((portal.require_dock && !lock.docked) || (portal.require_draining && lock.filling)) return false;
    state_->release(state_->shutters[i]);
    view.openings.open[i] = 1;
    return true;
  }
  if (state_->occupied(portal.shutter(), around)) return false;
  state_->shutters[i] = state_->add(portal.shutter(), uint32_t(i));
  view.openings.open[i] = 0;
  return true;
}

// Поднять, опустить или уложить сорванный лист. Отказ, если в новом положении или на освобождаемом месте кто-то
// стоит: на лежащем листе не поднять, под поднятым не опустить.
bool hull_bodies::turn_sheet(const hull_view& view, const size_t i, const occupants& around) {
  auto& sheets = view.sheets.state;
  const auto next = sheets[i] == panel_state::laid ? panel_state::raised : panel_state::laid;
  const auto check = [&](const bool raised) {
    const auto shape = state_->sheet_shape(i, raised);
    return state_->occupied(shape.GetPtr(), JPH::Mat44::sTranslation(shape->GetCenterOfMass()), around);
  };
  if (sheets[i] == panel_state::laid && check(false)) return false;
  if (check(next == panel_state::raised)) return false;
  if (next == panel_state::raised) {
    // На лежащий лист ставят ноги: проверяется слой над ним.
    auto lifted = layout_.panels[i];
    for (auto& p : lifted.contour) p += Vec3(0, .06f, 0);
    const auto points = lifted.points(false);
    JPH::Array<Vec3> hull(points.data(), points.data() + points.size());
    const auto made = JPH::ConvexHullShapeSettings(hull, .004f).Create();
    if (made.HasError())
      error{}("submarine_coop boat '{}': raised deck sheet {} has no convex hull above it: {}", layout_.name, i, made.GetError().c_str());
    const auto above = made.Get();
    if (state_->occupied(above.GetPtr(), JPH::Mat44::sTranslation(above->GetCenterOfMass()), around)) return false;
  }
  sheets[i] = next;
  state_->place_sheet(view, i);
  return true;
}

void hull_bodies::tear_sheet(const hull_view& view, const size_t i) {
  view.sheets.state.at(i) = panel_state::torn;
  state_->place_sheet(view, i);
}

bool hull_bodies::set_patch_stage(const hull_view& view, const size_t i, const uint8_t next, const occupants& around) {
  if (next > last_damage_stage)
    error{}("submarine_coop boat '{}': damage stage {} of '{}' is past the last stage {}", layout_.name, next,
            layout_.patches[i].id, last_damage_stage);
  auto& stage = view.patches.stages[i];
  if (const auto& aperture = layout_.patches[i].aperture) {
    const auto old_open = aperture->stages[stage];
    const auto new_open = aperture->stages[next];
    if (old_open.width != new_open.width || old_open.height != new_open.height) {
      const auto solid = aperture->solid(next);
      if (next < stage && std::ranges::any_of(solid, [&](const box& plate) { return state_->occupied(plate, around); }))
        return false;
      state_->replace_aperture(i, solid);
    }
  }
  stage = next;
  return true;
}

std::optional<target> hull_bodies::aim(const hull_view& view, const Vec3 eye, const Vec3 direction, const bool tool) const {
  // Руки упираются во всё, инструмент по обшивке — во всё, кроме настила.
  JPH::RayCastResult hit, tool_hit;
  const auto& query = state_->physics.GetNarrowPhaseQuery();
  const state::not_crew own;
  const bool blocked = query.CastRay({RVec3(eye), direction * reach}, hit, {}, own);
  const state::through_decking skip(*state_);
  const bool tool_blocked = query.CastRay({RVec3(eye), direction * reach}, tool_hit, {}, own, skip);
  float best = reach + .15f;
  std::optional<target> result;
  const auto test = [&](const target item, const box& shape, const float pad) {
    const auto inverse = shape.rotation.Conjugated();
    const auto local_eye = inverse * (eye - shape.centre);
    const auto ray = inverse * direction;
    const auto half = shape.half + Vec3::sReplicate(pad);
    float near = 0;
    float far = reach;
    for (int axis = 0; axis < 3; ++axis) {
      if (std::abs(ray[axis]) < 1e-5f) {
        if (std::abs(local_eye[axis]) > half[axis]) return;
        continue;
      }
      const float a = (-half[axis] - local_eye[axis]) / ray[axis];
      const float b = (half[axis] - local_eye[axis]) / ray[axis];
      near = std::max(near, std::min(a, b));
      far = std::min(far, std::max(a, b));
    }
    if (near > far || near >= best || (blocked && near > hit.mFraction * reach + .12f)) return;
    best = near;
    result = item;
  };
  for (size_t i = 0; i < layout_.devices.size(); ++i) {
    if (layout_.devices[i]) test({target_kind::device, uint32_t(i)}, layout_.devices[i]->model, .02f);
  }
  for (size_t i = 0; i < layout_.patches.size(); ++i) test({target_kind::hull, uint32_t(i)}, layout_.patches[i].panel, .04f);
  for (size_t i = 0; i < layout_.passages.size(); ++i) test({target_kind::door, uint32_t(i)}, layout_.passages[i].shutter(), .02f);
  // Лист настила — цель для рук: лежащий или поднятый по попаданию луча, сорванный — по проёму.
  if (!tool) {
    if (blocked && state_->kind_of(hit.mBodyID) == state::kind::sheet && hit.mFraction * reach < best) {
      best = hit.mFraction * reach;
      result = target{target_kind::panel, state_->indices[hit.mBodyID.GetIndex()]};
    }
    for (size_t i = 0; i < layout_.panels.size(); ++i) {
      if (view.sheets.state[i] != panel_state::torn || std::abs(direction.GetY()) < 1e-4f) continue;
      const float distance = (layout_.panels[i].contour.front().GetY() - eye.GetY()) / direction.GetY();
      if (distance <= 0 || distance >= best || (blocked && distance > hit.mFraction * reach + .12f)) continue;
      if (!layout_.panels[i].covers(eye + direction * distance)) continue;
      best = distance;
      result = target{target_kind::panel, uint32_t(i)};
    }
  }
  // Обшивка: целая ячейка — по попаданию луча в кусок коллизии, дыра — пересечением с её четырёхугольником.
  const bool cell_blocked = tool ? tool_blocked : blocked;
  const auto& cell_hit = tool ? tool_hit : hit;
  const auto consider_cell = [&](const tile cell, const float distance) {
    if (distance >= best || (cell_blocked && distance > cell_hit.mFraction * reach + .12f)) return;
    best = distance;
    result = target{target_kind::tile, uint32_t(cell)};
  };
  if (cell_blocked && state_->kind_of(cell_hit.mBodyID) == state::kind::chunk) {
    const auto shape = state_->physics.GetBodyInterface().GetShape(cell_hit.mBodyID);
    const auto* mesh = static_cast<const JPH::MeshShape*>(shape.GetPtr());
    const auto first = tile(mesh->GetTriangleUserData(cell_hit.mSubShapeID2));
    auto cell = layout_.plating.in_row(first, eye + direction * (cell_hit.mFraction * reach));
    // На границе прогона проекция может попасть в соседнюю дыру: тогда берётся ближайшая целая к началу.
    if (uint32_t(cell) < uint32_t(first)) cell = first;
    while (cell_state(view.plating, cell) == plating::holed && uint32_t(cell) > uint32_t(first)) cell = tile(uint32_t(cell) - 1);
    consider_cell(cell, cell_hit.mFraction * reach);
  }
  // Дыры в досягаемости: ячейки с центром ближе руки и шага сетки.
  const auto& grid = layout_.plating;
  const float near_enough = reach + grid.step;
  for (size_t i = 0; i < grid.size(); ++i) {
    const auto cell = tile(i);
    if (cell_state(view.plating, cell) != plating::holed || (grid.centre(cell) - eye).Length() > near_enough) continue;
    const auto k = grid.corners(cell);
    for (const auto& [a, b, c] : {std::array{0, 1, 2}, std::array{0, 2, 3}}) {
      const auto e1 = k[size_t(b)] - k[size_t(a)], e2 = k[size_t(c)] - k[size_t(a)];
      const auto p = direction.Cross(e2);
      const float det = e1.Dot(p);
      if (std::abs(det) < 1e-9f) continue;
      const auto t0 = eye - k[size_t(a)];
      const float u = t0.Dot(p) / det;
      const auto q = t0.Cross(e1);
      const float v = direction.Dot(q) / det;
      const float t = e2.Dot(q) / det;
      // Допуск: луч в центр ячейки идёт по общей диагонали двух треугольников.
      constexpr float edge = 1e-4f;
      if (u >= -edge && v >= -edge && u + v <= 1 + edge && t > 0 && t <= reach) consider_cell(cell, t);
    }
  }
  return result;
}

std::optional<float> hull_bodies::floor_under(const Vec3 at, const float distance) const {
  JPH::RayCastResult hit;
  const JPH::SpecifiedObjectLayerFilter solid(fixture_layer);
  if (!state_->physics.GetNarrowPhaseQuery().CastRay({RVec3(at), Vec3(0, -distance, 0)}, hit, {}, solid)) return std::nullopt;
  return at.GetY() - distance * hit.mFraction;
}

float hull_bodies::free_path(const Vec3 from, const Vec3 direction, const float limit) const {
  // Листы настила — решётка, вода проходит сквозь неё; кожух струям тоже не преграда: зазор под ним — забортная вода.
  class through_grating final : public JPH::BodyFilter {
  public:
    explicit through_grating(const state& owner) : owner(owner) {}
    bool ShouldCollide(const JPH::BodyID& body) const override {
      const auto what = owner.kind_of(body);
      return what != state::kind::sheet && what != state::kind::casing;
    }
    bool ShouldCollideLocked(const JPH::Body& body) const override { return ShouldCollide(body.GetID()); }

  private:
    const state& owner;
  } grating(*state_);
  JPH::RayCastResult hit;
  const JPH::SpecifiedObjectLayerFilter solid(fixture_layer);
  const bool blocked = state_->physics.GetNarrowPhaseQuery().CastRay({RVec3(from), direction * limit}, hit, {}, solid, grating);
  return (blocked ? hit.mFraction : 1.0f) * limit;
}

const ladder_zone* hull_bodies::ladder_at(const Vec3 feet) const {
  const auto found = std::ranges::find_if(layout_.ladders, [&](const ladder_zone& rungs) { return rungs.area.contains(feet); });
  return found == layout_.ladders.end() ? nullptr : &*found;
}

bool hull_bodies::fits(const JPH::Shape* shape, const Vec3 position, const Quat rotation) const {
  JPH::CollideShapeSettings settings;
  settings.mMaxSeparationDistance = 0;
  JPH::AllHitCollisionCollector<JPH::CollideShapeCollector> hits;
  const auto transform = JPH::RMat44::sRotationTranslation(rotation, RVec3(position)) * JPH::Mat44::sTranslation(shape->GetCenterOfMass());
  const JPH::SpecifiedObjectLayerFilter solid(fixture_layer);
  state_->physics.GetNarrowPhaseQuery().CollideShape(shape, Vec3::sOne(), transform, settings, RVec3(position), hits, {}, solid);
  return std::ranges::none_of(hits.mHits, [](const JPH::CollideShapeResult& hit) { return hit.mPenetrationDepth > .02f; });
}

collision_stats hull_bodies::plating_collision() const {
  collision_stats result;
  const auto& bodies = state_->physics.GetBodyInterface();
  for (const auto handle : state_->chunks) {
    const auto body = state_->jolt(handle);
    if (body.IsInvalid()) continue;
    const auto stats = bodies.GetShape(body)->GetStats();
    ++result.bodies;
    result.triangles += stats.mNumTriangles;
    result.bytes += stats.mSizeBytes + sizeof(JPH::Body);
  }
  return result;
}

Vec3 hull_bodies::gravity() const { return state_->physics.GetGravity(); }
const JPH::BodyInterface& hull_bodies::bodies() const { return state_->physics.GetBodyInterface(); }

crew_walker::crew_walker() : standing_(capsule(standing_height)), crouching_(capsule(crouch_height)) {}

kinesis::character_desc crew_walker::character(const std::string_view name, const JPH::BodyFilter* filter) const {
  kinesis::character_desc setting;
  setting.name = name;
  setting.shape = standing_;
  setting.padding = .015f;
  setting.support_height = crew_radius;
  setting.max_strength = 220.0f;
  setting.layer = actor_layer;
  setting.body_filter = filter;
  return setting;
}

Vec3 crew_walker::eye(const kinesis::character& actor, const crew_stance& stance) {
  return Vec3(actor->GetPosition()) + Vec3(0, stance.low ? crouching_eye : standing_eye, 0) +
         kinesis::jolt::to_jolt(stance.eye_offset);
}

void crew_walker::step(kinesis::character& actor, crew_stance& stance, const walk_input& input, const hull_bodies& hull,
                       const std::span<const kinesis::body_handle> pushed, kinesis::step_context& stepping,
                       const kinesis::body_registry& registry) const {
  const auto gravity = hull.gravity();
  const auto& handling = hull.layout().handling;
  stance.eye_offset *= std::exp(-tick_seconds / eye_settle);
  const bool ladder = hull.ladder_at(Vec3(actor->GetPosition())) != nullptr;
  const Vec3 direction = input.direction.LengthSq() > 1 ? input.direction.Normalized() : input.direction;
  if (input.crouch != stance.low) {
    const auto seen = eye(actor, stance);
    if (actor.set_shape(stepping, (input.crouch ? crouching_ : standing_).get(), .041f)) {
      stance.low = input.crouch;
      // Тело сменилось мгновенно, взгляд — нет: смещение глаза гаснет за несколько кадров.
      stance.eye_offset += kinesis::jolt::to_glm(seen - eye(actor, stance));
    }
  }
  const float walking = stance.low ? crouched_speed : walking_speed;
  const float immersion = std::clamp(input.immersion, 0.0f, 1.0f);
  const float speed = std::lerp(walking, std::min(walking, handling.neck_mps), immersion);
  // По лестнице идут и вверх, и вниз: Y направления поднимает.
  auto velocity = ladder ? direction * ladder_speed : direction * Vec3(1, 0, 1) * speed;
  if (const auto* zone = ladder ? hull.ladder_at(Vec3(actor->GetPosition())) : nullptr;
      zone && float(actor->GetPosition().GetY()) >= zone->stop)
    velocity.SetY(std::min(0.0f, velocity.GetY()));
  // Своя вертикальная скорость — прыжок и падение — хранится отдельно от того, что добавляет снос.
  const bool on_ground = actor.grounded();
  if (ladder) {
    stance.climb = 0;
  } else {
    stance.climb = on_ground ? 0.0f : stance.climb + gravity.GetY() * tick_seconds;
    // В воде по шею прыжок вдвое ниже.
    if (input.jump && on_ground) stance.climb = jump_speed * std::lerp(1.0f, .5f, immersion);
    velocity.SetY(stance.climb);
  }
  auto total = velocity + input.carried;
  // Несбитый цепляется руками за проём и стены и продвигается по своему ходу хотя бы на `grip`.
  const auto course = ladder ? direction : direction * Vec3(1, 0, 1);
  if (course.LengthSq() > .01f && handling.grip_mps > 0) {
    const auto way = course.Normalized();
    const float need = std::min(handling.grip_mps, speed) * std::min(1.0f, course.Length());
    const float along = total.Dot(way);
    if (along < need) total += way * (need - along);
  }
  actor->SetLinearVelocity(total);
  // На подвижное тело (ящик) не зашагивают — его толкают, а забраться можно прыжком: шаг выключен, пока тело в
  // пределах шага от капсулы.
  const auto& bodies = hull.bodies();
  const auto feet = Vec3(actor->GetPosition());
  const bool pushing = std::ranges::any_of(pushed, [&](const kinesis::body_handle handle) {
    const auto body = kinesis::jolt::to_jolt(registry.id(handle));
    if (body.IsInvalid()) return false;
    JPH::AABox around = bodies.GetTransformedShape(body).GetWorldSpaceBounds();
    around.ExpandBy(Vec3::sReplicate(crew_radius + .15f));
    return around.Contains(feet + Vec3(0, .1f, 0)) || around.Contains(feet + Vec3(0, step_up, 0));
  });
  const float rise = ladder || pushing ? 0 : (stance.low ? low_step_up : step_up);
  const float stick = ladder ? 0 : .18f;
  actor.update(stepping, tick_seconds, kinesis::jolt::to_glm(ladder ? Vec3::sZero() : gravity), rise, stick);
  // Упёрся головой — подъём кончился.
  if (stance.climb > 0) stance.climb = std::min(stance.climb, std::max(0.0f, actor->GetLinearVelocity().GetY()));
}

}
