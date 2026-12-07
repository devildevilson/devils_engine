#include "lab.h"

#include <Jolt/Core/Factory.h>
#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Geometry/ClosestPoint.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayerInterfaceTable.h>
#include <Jolt/Physics/Collision/BroadPhase/ObjectVsBroadPhaseLayerFilterTable.h>
#include <Jolt/Physics/Collision/ObjectLayerPairFilterTable.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/CollisionDispatch.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Ragdoll/Ragdoll.h>
#include <Jolt/RegisterTypes.h>

#include <algorithm>
#include <cfloat>
#include <chrono>
#include <format>
#include <cmath>
#include <iostream>
#include <limits>
#include <numbers>
#include <unordered_map>
#include <vector>

#include "devils_engine/utils/error.h"

#include "ragdoll.h"

namespace devils_engine::phy05 {
namespace {

constexpr float pi = std::numbers::pi_v<float>;
constexpr float actor_radius = crew_radius;
constexpr float item_radius = .055f;
constexpr float item_mass = 1.2f;
constexpr float cargo_mass = 18.0f;
constexpr float water_density = 1000.0f;
// Струя толкает персонажа не быстрее этого: больше плавания, но без телепортации.
constexpr float crew_jet_limit = 6.0f;
constexpr float body_jet_limit = 12.0f;
// Струя расширяется конусом: тангенс полуугла около 11°, как у затопленной турбулентной струи.
constexpr float jet_spread = .2f;
constexpr float jet_reach_limit = 20.0f;
// Сечение струи для доли, которую перекрывает тело: столько равных по площади точек диска.
constexpr int jet_samples = 64;
// Кукла встаёт не раньше, чем через столько шагов после последнего толчка (резкой смены скорости
// таза или груди, напора сильнее порога сбивания), и только простояв спокойно `settle_ticks`
// подряд: скорость таза и груди меньше `rest_linear` и `rest_angular`. Пороги — из PHY03.
constexpr uint64_t impact_ticks = 24;
constexpr int settle_ticks = 8;
constexpr float rest_linear = .5f;
constexpr float rest_angular = 1.35f;
constexpr float impact_linear = .85f;
constexpr float impact_angular = 3.2f;
// Подъём: из почти вертикального корпуса быстро, из лежачего дольше; столько же догоняет глаз.
constexpr int rise_quick = 12;
constexpr int rise_ticks = 36;
// Где встать: точки на кольцах вокруг таза; таз на суше — не выше этого над полом (кукла может и
// остаться стоять), в воде — любой.
constexpr std::array rise_rings{0.0f, .14f, .28f, .42f, .56f, .70f};
constexpr float rise_lying = 1.0f;
// Падая, верх тела клонится вперёд с такой скоростью на высоте головы: кукла без мышц иначе может
// остаться стоять.
constexpr float fall_tip = .8f;
constexpr float submerged_drag = 1.5f;
// Шаг: идущий сам зашагивает на кромку до 0,45 м (высокая ступень, край настила над трюмом),
// присевший — до 0,25 м. Прыжок: 3,7 м/с вверх — около 0,7 м, на ящик или высокий уступ.
constexpr float step_up = .45f;
constexpr float low_step_up = .25f;
constexpr float jump_speed = 3.7f;
constexpr float standing_height = 1.76f;
constexpr float crouch_height = .99f;
constexpr float seal_tolerance = .05f;
// Трещина — щель такой ширины вдоль ячейки.
constexpr float crack_width = .002f;
constexpr float head_dead_band = .0005f;
constexpr uint64_t chunk_marker = uint64_t(1) << 40;
constexpr uint64_t panel_marker = uint64_t(1) << 41;
constexpr uint64_t casing_marker = uint64_t(1) << 42;
// Тело кожуха собирает столько треугольников подряд: разрыв пересобирает только свои куски.
constexpr size_t casing_chunk = 256;
// Пловец лежит: капсула вдоль хода. Плечи шире, но в отверстие человек входит, разворачиваясь
// боком, поэтому радиус — толщина корпуса тела. В воде тело собрано (ноги поджаты), поэтому
// капсула короче роста.
constexpr float swim_radius = .22f;
constexpr float swim_length = 1.1f;
// Камера догоняет глаз после смены тела (лёг в воду, встал, присел) за эту постоянную времени.
constexpr float eye_settle = .12f;
// Центр пловца над точкой ног присевшего: туда переносится тело при входе в воду.
constexpr float swim_lift = .495f;
constexpr float swim_turn = 3.0f;
// Отрезанный кусок обшивки ищется заливкой не дальше стольких ячеек: больше — это сам корпус.
constexpr size_t piece_limit = 4096;
constexpr JPH::ObjectLayer fixture_layer = 0;
constexpr JPH::ObjectLayer cargo_layer = 1;
constexpr JPH::ObjectLayer ragdoll_layer = 2;
using JPH::RVec3;

constexpr std::array leak_rate{0.0f, .20f, .60f, 1.55f};
constexpr std::array damage_colors{0u, 0xdcb965u, 0xe38148u, 0xe45843u};

JPH::RefConst<JPH::Shape> swimmer() {
  return new JPH::RotatedTranslatedShape(Vec3::sZero(), Quat::sRotation(Vec3::sAxisX(), pi / 2),
    new JPH::CapsuleShape(swim_length / 2 - swim_radius, swim_radius));
}

// Взгляд лежащего начинается в его голове: лучи прицела не видят собственных звеньев.
class not_doll final : public JPH::ObjectLayerFilter {
public:
  bool ShouldCollide(const JPH::ObjectLayer layer) const override { return layer != ragdoll_layer; }
};

float smoothstep(const float value) { return value * value * (3 - 2 * value); }

// Мелкий предмет проплывает мимо человека: капсула его не замечает. Ящик толкает и упирается.
class skip_body final : public JPH::BodyFilter {
public:
  bool ShouldCollide(const JPH::BodyID& body) const override { return body != skipped; }
  bool ShouldCollideLocked(const JPH::Body& body) const override { return body.GetID() != skipped; }
  JPH::BodyID skipped;
};

// Листы настила — решётка: вода и струи проходят сквозь неё, по ней только ходят. Кожух струям
// тоже не преграда: зазор под ним — забортная вода.
class through_grating final : public JPH::BodyFilter {
public:
  bool ShouldCollideLocked(const JPH::Body& body) const override { return (body.GetUserData() & (panel_marker | casing_marker)) == 0; }
};

// Инструмент видит обшивку сквозь настил: лучи для него пропускают палубу-настил и секции.
class through_decking final : public JPH::BodyFilter {
public:
  explicit through_decking(const JPH::BodyID decking) : decking(decking) {}
  bool ShouldCollideLocked(const JPH::Body& body) const override {
    return body.GetID() != decking && (body.GetUserData() & panel_marker) == 0;
  }

private:
  JPH::BodyID decking;
};

JPH::RefConst<JPH::Shape> capsule(const float height) {
  const float half_height = height / 2;
  return new JPH::RotatedTranslatedShape(Vec3(0, half_height, 0), Quat::sIdentity(),
    new JPH::CapsuleShape(half_height - actor_radius, actor_radius));
}

// Затягивание к устью со стороны, откуда вода уходит: направление и скорость потока в точке.
std::optional<std::pair<Vec3, float>> suction(const jet& stream, const Vec3 point, const float pad) {
  const auto rel = point - stream.mouth;
  if (rel.Dot(stream.axis) >= -.02f) return std::nullopt;
  const float distance = rel.Length();
  if (distance > 4 * stream.radius + .3f + pad) return std::nullopt;
  const float near = std::min(1.0f, (stream.radius + pad) / std::max(distance, 1e-3f));
  return std::pair{(stream.mouth + stream.axis * .1f - point).Normalized(), stream.speed * near * near};
}

Vec3 closest_on_segment(const Vec3 a, const Vec3 b, const Vec3 point) {
  const auto line = b - a;
  const float length = line.LengthSq();
  const float t = length > 1e-12f ? std::clamp((point - a).Dot(line) / length, 0.0f, 1.0f) : 0.0f;
  return a + line * t;
}

// Касание тела струёй: доля сечения струи, которую закрывает тело, и расстояние от устья, где
// тело первым встречает струю.
struct jet_contact {
  float share, along;
};

std::optional<jet_contact> contact(const jet& stream, const Vec3 a, const Vec3 b, const float radius) {
  if (stream.spray || stream.flow <= 0) return std::nullopt;
  const float xa = (a - stream.mouth).Dot(stream.axis), xb = (b - stream.mouth).Dot(stream.axis);
  if (std::max(xa, xb) + radius < -.02f) return std::nullopt;
  const float along = std::max(0.0f, std::min(xa, xb) - radius);
  if (along > stream.length) return std::nullopt;
  const float width = stream.width(along);
  const auto centre = stream.centre(along);
  const auto e1 = stream.axis.GetNormalizedPerpendicular(), e2 = stream.axis.Cross(e1);
  const auto flat = [&](const Vec3 p) { return p - stream.axis * (p - centre).Dot(stream.axis); };
  const auto pa = flat(a), pb = flat(b);
  int covered = 0;
  for (int k = 0; k < jet_samples; ++k) {
    // Подсолнух: точки диска равной площади.
    const float r = width * std::sqrt((float(k) + .5f) / jet_samples), angle = 2.39996323f * float(k);
    const auto q = centre + (e1 * std::cos(angle) + e2 * std::sin(angle)) * r;
    if ((closest_on_segment(pa, pb, q) - q).LengthSq() <= radius * radius) ++covered;
  }
  if (covered == 0) return std::nullopt;
  return jet_contact{float(covered) / jet_samples, along};
}

// Средняя скорость воды в сечении конуса: поток импульса ρ·π·b²·u² сохраняется.
float mean_speed(const jet& stream, const float along) {
  const float width = stream.width(along);
  return std::min(stream.speed, std::sqrt(stream.momentum(along) / (water_density * pi * width * width)));
}

uint64_t mix(uint64_t x) {
  x += 0x9e3779b97f4a7c15ull;
  x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
  x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
  return x ^ (x >> 31);
}

// Детерминированная доля [0, 1) от seed и целых ключей.
float unit(const uint32_t seed, const uint64_t a, const uint64_t b = 0, const uint64_t c = 0) {
  const auto h = mix(mix(mix(uint64_t(seed) ^ 0x5048593035ull) ^ a) ^ (b * 0x100000001b3ull)) ^ c;
  return float(mix(h) >> 40) / float(uint64_t(1) << 24);
}

}

float jet::momentum(const float along) const {
  const float damp = fade > 0 && wet > 0 ? std::exp(-std::clamp(along, 0.0f, wet) / fade) : 1.0f;
  return water_density * flow * speed * damp;
}

float jet::width(const float along) const { return radius + jet_spread * std::max(0.0f, along); }

// В воздухе струя падает: за время пути along / speed середина опускается на g·t²/2, но не ниже
// пола, по которому вода растекается.
Vec3 jet::centre(const float along) const {
  auto point = mouth + axis * along;
  if (!ballistic || speed <= 1e-3f) return point;
  const float time = std::max(0.0f, along) / speed;
  point.SetY(std::max(point.GetY() - .5f * gravity_acceleration * time * time, std::min(point.GetY(), floor + std::min(width(along), .3f))));
  return point;
}

runtime::runtime() {
  if (JPH::Factory::sInstance) utils::error{}("PHY05: Jolt factory already exists");
  JPH::RegisterDefaultAllocator();
  JPH::Factory::sInstance = new JPH::Factory;
  JPH::RegisterTypes();
}

runtime::~runtime() {
  JPH::UnregisterTypes();
  delete JPH::Factory::sInstance;
  JPH::Factory::sInstance = nullptr;
}

struct lab::world {
  const boat_layout& layout;
  JPH::BroadPhaseLayerInterfaceTable broad{3, 1};
  JPH::ObjectLayerPairFilterTable pairs{3};
  std::unique_ptr<JPH::ObjectVsBroadPhaseLayerFilterTable> layers;
  JPH::PhysicsSystem physics;
  // Временная память шага Jolt растёт с числом тел: куски обшивки — сотни тел.
  JPH::TempAllocatorImpl scratch{16 * 1024 * 1024};
  JPH::JobSystemSingleThreaded jobs{JPH::cMaxPhysicsJobs};
  std::vector<JPH::BodyID> fixed;
  std::vector<JPH::BodyID> shutters;
  std::vector<std::vector<JPH::BodyID>> aperture_bodies;
  std::vector<JPH::BodyID> chunk_bodies;
  // Кожух: 1 — треугольник цел; тела — куски по `casing_chunk` треугольников.
  std::vector<uint8_t> casing;
  std::vector<JPH::BodyID> casing_bodies;
  JPH::BodyID cargo_id;
  JPH::BodyID item_id;
  skip_body passing;
  // Настил над днищем: по нему ходят, а инструмент проходит насквозь.
  JPH::BodyID decking;
  JPH::RefConst<JPH::Shape> standing = capsule(standing_height);
  JPH::RefConst<JPH::Shape> crouching = capsule(crouch_height);
  JPH::RefConst<JPH::Shape> swimming = swimmer();
  bool swim = false;
  // Голова пловца: +1 — по оси капсулы, −1 — назад. Капсула симметрична, разворот назад — смена головы.
  float head = 1;
  // Лёжа упёрся: сколько шагов нет хода, и сколько ещё держаться вертикально.
  int stalled = 0;
  int upright_hold = 0;
  std::vector<JPH::BodyID> panel_bodies;
  std::vector<panel_state> panels;
  JPH::Ref<JPH::CharacterVirtual> actor;
  std::vector<float> water;
  std::vector<uint8_t> cracks;
  // Состояние ячеек обшивки — по 2 бита, четыре ячейки в байте.
  std::vector<uint8_t> plates;
  using leak = hull_leak;
  std::vector<leak> leaks;
  std::unordered_map<uint32_t, uint32_t> leak_of;
  bool leaks_dirty = true;
  std::vector<float> patch_flow;
  std::vector<float> door_flows;
  // Напор отсеков на этом шаге: свободная поверхность или давление залитого целиком.
  std::vector<float> heads;
  std::vector<bool> filled;
  std::vector<jet> jets;
  std::optional<size_t> suit;
  float exposure = 0;
  bool disabled = false;
  // Сила струй на теле на этом шаге.
  float force = 0;
  // Своя вертикальная скорость человека: прыжок и падение, без воды.
  float climb = 0;
  // Человек стоит (идёт, плывёт), лежит куклой или встаёт.
  enum class stance : uint8_t { upright, fallen, rising };
  stance mode = stance::upright;
  JPH::Ref<JPH::RagdollSettings> recipe = make_ragdoll(ragdoll_layer);
  JPH::Ref<JPH::Ragdoll> doll;
  // Покой куклы: шаг последнего толчка, спокойные шаги подряд, прошлые скорости таза и груди.
  uint64_t last_impact = 0, next_try = 0;
  int quiet = 0;
  std::array<std::pair<Vec3, Vec3>, 2> core_motion{};
  // Подъём: поза куклы в начале и сколько шагов прошло из скольких.
  std::array<limb_pose, limb_count> rise_from{};
  int rise_age = 0, rise_length = 0;
  // Куда человек обращён: последнее горизонтальное направление хода.
  Vec3 facing = Vec3::sAxisX();
  // Остаток прежнего положения глаза после смены тела; гаснет за `eye_tau`.
  Vec3 eye_offset = Vec3::sZero();
  float eye_tau = eye_settle;
  // Источники воды по ключу (проём, течь по первой ячейке, вставка): площадь и возраст напора.
  struct surge_mark {
    float area = 0, age = 0;
    bool seen = false;
  };
  std::unordered_map<uint64_t, surge_mark> sources;
  // Течь узнаётся по ячейкам прошлого тика: заваренный край или разделение не делают её новой.
  struct leak_key {
    uint32_t cell, key;
    bool crack;
  };
  std::vector<leak_key> leak_keys;

  uint32_t leak_identity(const hull_leak& entry) const {
    auto key = uint32_t(std::ranges::min(entry.cells));
    std::optional<uint32_t> known;
    for (const auto cell : entry.cells) {
      const auto it = std::ranges::lower_bound(leak_keys, uint32_t(cell), {}, &leak_key::cell);
      if (it != leak_keys.end() && it->cell == uint32_t(cell) && it->crack == entry.crack)
        known = std::min(known.value_or(it->key), it->key);
    }
    return known.value_or(key);
  }
  std::vector<impact_record> impacts;
  mutable std::vector<tile> scratch_cells;
  bool low = false;
  bool wet = false;
  bool latched = false;
  bool fill_requested = false;
  bool reactor_on = true;
  bool relay_ok = true;
  bool local_ok = true;
  bool pump_on = true;
  bool head_ok = true;
  bool lamp_on = false;
  float heading = 0;
  float desired_heading = 0;
  uint64_t tick = 0;

  explicit world(const boat_layout& design)
    : layout(design), shutters(layout.passages.size()), aperture_bodies(layout.patches.size()),
      chunk_bodies(layout.plating.chunks),
      casing(layout.casing ? layout.casing->faces.size() : 0, 1),
      casing_bodies((casing.size() + casing_chunk - 1) / casing_chunk), panel_bodies(layout.panels.size()), panels(layout.panels.size(), panel_state::laid),
      water(layout.compartments.size()), cracks(layout.patches.size()),
      plates((layout.plating.size() + 3) / 4), patch_flow(layout.patches.size()),
      door_flows(layout.passages.size()), heads(layout.compartments.size()) {
    for (size_t i = 0; i < cracks.size(); ++i) {
      cracks[i] = layout.patches[i].initial_damage;
    }
    const auto working = [&](const device kind) {
      const auto& item = layout.devices[size_t(kind)];
      return !item || !item->initial_fault;
    };
    relay_ok = working(device::relay);
    local_ok = working(device::local);
    head_ok = working(device::head);
    broad.MapObjectToBroadPhaseLayer(fixture_layer, JPH::BroadPhaseLayer(0));
    broad.MapObjectToBroadPhaseLayer(cargo_layer, JPH::BroadPhaseLayer(0));
    broad.MapObjectToBroadPhaseLayer(ragdoll_layer, JPH::BroadPhaseLayer(0));
    pairs.EnableCollision(fixture_layer, cargo_layer);
    pairs.EnableCollision(cargo_layer, cargo_layer);
    pairs.EnableCollision(fixture_layer, ragdoll_layer);
    pairs.EnableCollision(cargo_layer, ragdoll_layer);
    pairs.EnableCollision(ragdoll_layer, ragdoll_layer);
    layers = std::make_unique<JPH::ObjectVsBroadPhaseLayerFilterTable>(broad, 1, pairs, 3);
    physics.Init(512 + layout.plating.chunks + uint32_t(casing_bodies.size()) + uint32_t(layout.panels.size()) + uint32_t(limb_count), 0, 4096, 4096, broad, *layers, pairs);
    JPH::TriangleList triangles;
    const auto collide = [&](const shell_face& face) {
      for (const auto indices : {std::array{0, 1, 2}, std::array{0, 2, 3}}) {
        const auto a = face[indices[0]], b = face[indices[1]], c = face[indices[2]];
        // Второй треугольник у граней-треугольников {a, b, c, c} вырожден; мелкие настоящие —
        // нет (загрузчик уже отказал вырожденным по высоте).
        if ((b - a).Cross(c - a).LengthSq() > 1e-12f)
          triangles.emplace_back(a, b, c);
      }
    };
    // Выносные части — отдельное тело: инструмент сквозь них не бьёт, в отличие от настила.
    for (const auto& part : layout.appendages) {
      if (part.collision) std::ranges::for_each(part.faces, collide);
    }
    if (!triangles.empty()) {
      const auto outside = JPH::MeshShapeSettings(triangles).Create();
      if (outside.HasError()) utils::error{}("PHY05: could not build hull appendages: {}", outside.GetError().c_str());
      const auto body = physics.GetBodyInterface().CreateAndAddBody(
        JPH::BodyCreationSettings(outside.Get(), RVec3::sZero(), Quat::sIdentity(), JPH::EMotionType::Static, fixture_layer),
        JPH::EActivation::DontActivate);
      if (body.IsInvalid()) utils::error{}("PHY05: no body slot for hull appendages");
      fixed.push_back(body);
      triangles.clear();
    }
    for (const auto& face : layout.shell) collide(face);
    if (!triangles.empty()) {
      const auto shell = JPH::MeshShapeSettings(triangles).Create();
      if (shell.HasError()) utils::error{}("PHY05: could not build pressure hull: {}", shell.GetError().c_str());
      const auto hull_body = physics.GetBodyInterface().CreateAndAddBody(
        JPH::BodyCreationSettings(shell.Get(), RVec3::sZero(), Quat::sIdentity(), JPH::EMotionType::Static, fixture_layer),
        JPH::EActivation::DontActivate);
      if (hull_body.IsInvalid()) utils::error{}("PHY05: no body slot for pressure hull");
      fixed.push_back(hull_body);
      if (layout.plating.size()) decking = hull_body;
    }
    for (const auto& fixture : layout.fixtures) {
      fixed.push_back(add(fixture));
    }
    for (const auto& item : layout.devices) {
      if (item && item->collision) fixed.push_back(add(item->model));
    }
    for (size_t i = 0; i < layout.passages.size(); ++i) {
      if (!layout.passages[i].open_at_start) shutters[i] = add(layout.passages[i].shutter());
    }
    for (size_t i = 0; i < layout.patches.size(); ++i) {
      const auto& aperture = layout.patches[i].aperture;
      if (aperture) replace_aperture(i, aperture->solid(cracks[i]));
    }
    for (const auto& hit : layout.hits) {
      if (hit.profile) stamp_profile(hit, false);
      else stamp(hit.at, hit.radius, hit.crack, false);
    }
    for (uint32_t chunk = 0; chunk < layout.plating.chunks; ++chunk) {
      rebuild_chunk(chunk);
    }
    for (size_t chunk = 0; chunk < casing_bodies.size(); ++chunk) {
      rebuild_casing(chunk);
    }
    for (size_t i = 0; i < panels.size(); ++i) {
      place_panel(i);
    }
    collect_leaks();
    compute_heads();
    auto crate = cargo();
    crate.centre = layout.cargo_spawn;
    cargo_id = add(crate, true);
    if (layout.item_spawn) {
      JPH::BodyCreationSettings settings(new JPH::SphereShape(item_radius), RVec3(*layout.item_spawn), Quat::sIdentity(),
        JPH::EMotionType::Dynamic, cargo_layer);
      settings.mFriction = .4f;
      settings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
      settings.mMassPropertiesOverride.mMass = item_mass;
      settings.mMotionQuality = JPH::EMotionQuality::LinearCast;
      item_id = physics.GetBodyInterface().CreateAndAddBody(settings, JPH::EActivation::Activate);
      if (item_id.IsInvalid()) utils::error{}("PHY05: no body slot for the loose item");
      passing.skipped = item_id;
    }
    JPH::CharacterVirtualSettings setting;
    setting.mShape = standing;
    setting.mCharacterPadding = .015f;
    setting.mSupportingVolume = JPH::Plane(Vec3::sAxisY(), -actor_radius);
    setting.mMaxStrength = 220.0f;
    actor = new JPH::CharacterVirtual(&setting, RVec3(layout.spawn), Quat::sIdentity(), 0, &physics);
    actor->RefreshContacts({}, {}, {}, {}, scratch);
    // Кукла живёт всё время, а в мире — только пока человек лежит.
    doll = recipe->CreateRagdoll(1, 0, &physics);
    if (doll == nullptr || doll->GetBodyCount() != limb_count)
      utils::error{}("PHY05 '{}': no body slots for the {} limbs of the crew ragdoll", layout.name, limb_count);
  }

  ~world() {
    if (mode == stance::fallen) doll->RemoveFromPhysicsSystem();
    doll = nullptr;
    actor = nullptr;
    for (const auto body : fixed) {
      remove(body);
    }
    for (const auto body : shutters) {
      if (!body.IsInvalid()) remove(body);
    }
    for (const auto& cover : aperture_bodies) {
      for (const auto body : cover) {
        remove(body);
      }
    }
    for (const auto body : chunk_bodies) {
      if (!body.IsInvalid()) remove(body);
    }
    for (const auto body : casing_bodies) {
      if (!body.IsInvalid()) remove(body);
    }
    for (const auto body : panel_bodies) {
      if (!body.IsInvalid()) remove(body);
    }
    remove(cargo_id);
    if (!item_id.IsInvalid()) remove(item_id);
  }

  static box cargo() { return {{0, 0, 0}, {.28f, .28f, .28f}, 0xbe8d55}; }

  JPH::BodyID add(const box& shape, const bool dynamic = false) {
    JPH::BodyCreationSettings settings(new JPH::BoxShape(shape.half, .020f), RVec3(shape.centre), shape.rotation,
      dynamic ? JPH::EMotionType::Dynamic : JPH::EMotionType::Static, dynamic ? cargo_layer : fixture_layer);
    settings.mFriction = .52f;
    if (dynamic) {
      settings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
      settings.mMassPropertiesOverride.mMass = cargo_mass;
      settings.mMotionQuality = JPH::EMotionQuality::LinearCast;
    }
    const auto result = physics.GetBodyInterface().CreateAndAddBody(settings, dynamic ? JPH::EActivation::Activate
                                                                                     : JPH::EActivation::DontActivate);
    if (result.IsInvalid()) utils::error{}("PHY05: Jolt body pool exhausted at tick {}", tick);
    return result;
  }

  void remove(const JPH::BodyID body) {
    auto& bodies = physics.GetBodyInterface();
    bodies.RemoveBody(body);
    bodies.DestroyBody(body);
  }

  bool open(const passage which) const { return shutters[size_t(which)].IsInvalid(); }
  float height(const region area) const {
    if (area == region::outside) return layout.surface();
    if (size_t(area) >= water.size()) return 0;
    return layout.compartments[size_t(area)].depth_at(water[size_t(area)]);
  }

  // Точное пересечение возвращаемой коллизии с персонажем, ящиком и предметом, включая повёрнутые плиты.
  bool occupied(const box& shape) const {
    const JPH::Ref<JPH::Shape> plate = new JPH::BoxShape(shape.half, 0);
    return occupied(plate.GetPtr(), JPH::Mat44::sRotationTranslation(shape.rotation, shape.centre));
  }

  bool occupied(const JPH::Shape* plate_shape, const JPH::Mat44 plate_transform) const {
    const JPH::RefConst<JPH::Shape> plate = plate_shape;
    JPH::CollideShapeSettings settings;
    settings.mMaxSeparationDistance = .015f;
    const auto touches = [&](const JPH::Shape* other, const JPH::Mat44 transform) {
      JPH::AnyHitCollisionCollector<JPH::CollideShapeCollector> hit;
      JPH::CollisionDispatch::sCollideShapeVsShape(plate.GetPtr(), other, Vec3::sOne(), Vec3::sOne(), plate_transform,
        transform, JPH::SubShapeIDCreator(), JPH::SubShapeIDCreator(), settings, hit);
      return hit.HadHit();
    };
    const auto& bodies = physics.GetBodyInterface();
    if (mode == stance::fallen) {
      for (size_t i = 0; i < limb_count; ++i) {
        const auto id = doll->GetBodyID(int(i));
        if (touches(bodies.GetShape(id).GetPtr(), JPH::Mat44(bodies.GetCenterOfMassTransform(id)))) return true;
      }
    } else {
      const auto* actor_shape = actor->GetShape();
      const auto turn = actor->GetRotation();
      const auto actor_position = Vec3(actor->GetPosition());
      if (touches(actor_shape, JPH::Mat44::sRotationTranslation(turn, actor_position + turn * actor_shape->GetCenterOfMass())))
        return true;
    }
    for (const auto body : {cargo_id, item_id}) {
      if (!body.IsInvalid() && touches(bodies.GetShape(body).GetPtr(), JPH::Mat44(bodies.GetCenterOfMassTransform(body))))
        return true;
    }
    return false;
  }

  plating plate(const tile which) const {
    const auto i = uint32_t(which);
    return plating((plates[i >> 2] >> ((i & 3) * 2)) & 3);
  }

  void put(const tile which, const plating value) {
    const auto i = uint32_t(which);
    auto& packed = plates[i >> 2];
    const int shift = int(i & 3) * 2;
    packed = uint8_t((packed & ~(3 << shift)) | (int(value) << shift));
  }

  JPH::RefConst<JPH::Shape> panel_shape(const size_t i, const bool raised) const {
    const auto points = layout.panels[i].points(raised);
    JPH::Array<Vec3> hull(points.data(), points.data() + points.size());
    const auto shape = JPH::ConvexHullShapeSettings(hull, .004f).Create();
    if (shape.HasError()) utils::error{}("PHY05: deck panel {} collision failed: {}", i, shape.GetError().c_str());
    return shape.Get();
  }

  void place_panel(const size_t i) {
    auto& body = panel_bodies[i];
    if (!body.IsInvalid()) remove(body);
    body = {};
    if (panels[i] == panel_state::torn) return;
    JPH::BodyCreationSettings creation(panel_shape(i, panels[i] == panel_state::raised), RVec3::sZero(), Quat::sIdentity(),
      JPH::EMotionType::Static, fixture_layer);
    creation.mUserData = panel_marker | i;
    creation.mFriction = .6f;
    body = physics.GetBodyInterface().CreateAndAddBody(creation, JPH::EActivation::DontActivate);
    if (body.IsInvalid()) utils::error{}("PHY05: no body slot for deck panel {} at tick {}", i, tick);
  }

  // Поднять, опустить или уложить сорванную секцию. Отказ, если в новом положении или на
  // освобождаемом месте кто-то стоит: на лежащей секции не поднять, под поднятой не опустить.
  bool turn_panel(const size_t i) {
    const auto next = panels[i] == panel_state::laid ? panel_state::raised : panel_state::laid;
    const auto check = [&](const bool raised) {
      const auto shape = panel_shape(i, raised);
      return occupied(shape.GetPtr(), JPH::Mat44::sTranslation(shape->GetCenterOfMass()));
    };
    // На лежащую секцию ставят ноги: проверяется слой над ней.
    if (panels[i] == panel_state::laid && check(false)) return false;
    if (check(next == panel_state::raised)) return false;
    if (next == panel_state::raised) {
      auto lifted = layout.panels[i];
      for (auto& p : lifted.contour) {
        p += Vec3(0, .06f, 0);
      }
      const auto points = lifted.points(false);
      JPH::Array<Vec3> hull(points.data(), points.data() + points.size());
      const auto made = JPH::ConvexHullShapeSettings(hull, .004f).Create();
      if (made.HasError())
        utils::error{}("PHY05: raised deck panel {} has no convex hull above it: {}", i, made.GetError().c_str());
      const auto above = made.Get();
      if (occupied(above.GetPtr(), JPH::Mat44::sTranslation(above->GetCenterOfMass()))) return false;
    }
    panels[i] = next;
    place_panel(i);
    return true;
  }

  // Струя снизу срывает лежащую секцию, если поток импульса ρ·Q·v больше её удержания.
  void tear_panels() {
    for (size_t i = 0; i < panels.size(); ++i) {
      if (panels[i] != panel_state::laid) continue;
      const auto& sheet = layout.panels[i];
      const float level = sheet.contour.front().GetY();
      for (const auto& stream : jets) {
        if (stream.spray || stream.axis.GetY() < .5f || stream.mouth.GetY() > level) continue;
        const auto rise = (level - stream.mouth.GetY()) / stream.axis.GetY();
        if (rise > stream.length) continue;
        if (!sheet.covers(stream.mouth + stream.axis * rise)) continue;
        if (stream.momentum(rise) <= sheet.hold) continue;
        panels[i] = panel_state::torn;
        place_panel(i);
        break;
      }
    }
  }

  // Резак: ячейка становится дырой. Если разрез отделил кусок обшивки от остального корпуса,
  // кусок выпадает целиком. Кусок — связная область недырявых ячеек меньше `piece_limit`.
  bool cut(const tile which) {
    if (plate(which) == plating::holed) return false;
    std::vector<std::pair<tile, plating>> updates{{which, plating::holed}};
    const auto& grid = layout.plating;
    std::vector<tile> start, queue, around;
    std::unordered_map<uint32_t, bool> seen;  // ячейка → принадлежит корпусу
    seen[uint32_t(which)] = false;
    grid.neighbours(which, start);
    for (const auto first : start) {
      if (plate(first) == plating::holed || seen.contains(uint32_t(first))) continue;
      std::vector<tile> piece{first};
      queue.assign(1, first);
      seen[uint32_t(first)] = false;
      bool anchored = false;
      while (!queue.empty() && !anchored) {
        const auto cell = queue.back();
        queue.pop_back();
        grid.neighbours(cell, around);
        for (const auto other : around) {
          if (plate(other) == plating::holed) continue;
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
        for (const auto cell : piece) {
          seen[uint32_t(cell)] = true;
        }
        continue;
      }
      for (const auto cell : piece) {
        updates.push_back({cell, plating::holed});
      }
    }
    return change(updates, false);
  }

  // Кусок коллизии: двусторонние треугольники целых, заваренных и треснувших ячеек
  // (симуляция Jolt не видит обратных сторон). В данных треугольника — номер ячейки.
  void rebuild_chunk(const uint32_t chunk) {
    auto& body = chunk_bodies[chunk];
    if (!body.IsInvalid()) remove(body);
    body = {};
    layout.plating.chunk_cells(chunk, scratch_cells);
    // Подряд идущие недырявые ячейки ряда — один четырёхугольник: рельсы ряда прямые, так что
    // это та же поверхность. Ячейку под прицелом находит точка попадания (`hull_grid::in_row`).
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
    std::optional<tile> run_first, run_last;
    for (const auto cell : scratch_cells) {
      const bool solid = plate(cell) != plating::holed;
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
    JPH::MeshShapeSettings settings(triangles);
    settings.mPerTriangleUserData = true;
    const auto shape = settings.Create();
    if (shape.HasError()) utils::error{}("PHY05: hull chunk {} collision failed: {}", chunk, shape.GetError().c_str());
    JPH::BodyCreationSettings creation(shape.Get(), RVec3::sZero(), Quat::sIdentity(), JPH::EMotionType::Static, fixture_layer);
    creation.mUserData = chunk_marker | chunk;
    body = physics.GetBodyInterface().CreateAndAddBody(creation, JPH::EActivation::DontActivate);
    if (body.IsInvalid()) utils::error{}("PHY05: no body slot for hull chunk {} at tick {}", chunk, tick);
  }

  // Кусок кожуха: двусторонние треугольники целых граней, как у обшивки.
  void rebuild_casing(const size_t chunk) {
    auto& body = casing_bodies[chunk];
    if (!body.IsInvalid()) remove(body);
    body = {};
    JPH::TriangleList triangles;
    const auto& faces = layout.casing->faces;
    for (size_t i = chunk * casing_chunk; i < std::min(faces.size(), (chunk + 1) * casing_chunk); ++i) {
      if (!casing[i]) continue;
      const auto& [a, b, c] = faces[i];
      triangles.emplace_back(a, b, c, 0, uint32_t(i));
      triangles.emplace_back(a, c, b, 0, uint32_t(i));
    }
    if (triangles.empty()) return;
    const auto shape = JPH::MeshShapeSettings(triangles).Create();
    if (shape.HasError()) utils::error{}("PHY05: casing chunk {} collision failed: {}", chunk, shape.GetError().c_str());
    JPH::BodyCreationSettings creation(shape.Get(), RVec3::sZero(), Quat::sIdentity(), JPH::EMotionType::Static, fixture_layer);
    creation.mUserData = casing_marker | chunk;
    body = physics.GetBodyInterface().CreateAndAddBody(creation, JPH::EActivation::DontActivate);
    if (body.IsInvalid()) utils::error{}("PHY05: no body slot for casing chunk {} at tick {}", chunk, tick);
  }

  // Удар снаружи по кожуху. Досягаемость — ячейки обшивки с центром ближе `reach` к отрезку хода
  // (точка удара ± `half` вдоль `run`; без них — ближайшая ячейка) и грани кожуха ближе
  // √(reach² + зазор²). Доля досягаемых ячеек под целым кожухом до удара — то, что кожух берёт на
  // себя; сам он в досягаемости рвётся. Множитель размеров удара по обшивке — `1 − absorb · доля`.
  // Начальные удары TAVL (`built` = false) описывают уже итог по обшивке: кожух над ними только рвётся.
  float shield(const Vec3 at, const float reach, const Vec3 run, const float half, const bool built) {
    if (!layout.casing) return 1;
    const auto& cover = *layout.casing;
    const auto& grid = layout.plating;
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
      if (d > reach) continue;
      ++reached;
      const auto face = cover.front[i];
      if (face < 0) continue;
      covered += casing[size_t(face)];
      torn[size_t(face)] = 1;
    }
    if (reached == 0 && nearest && closest <= reach + grid.step) {
      reached = 1;
      const auto face = cover.front[size_t(*nearest)];
      if (face >= 0) {
        covered = casing[size_t(face)];
        torn[size_t(face)] = 1;
      }
    }
    // Грань рвётся, если её касается круг радиуса `reach` на кожухе над точкой удара; зазор —
    // у ближайшей к удару ячейки.
    const float local = nearest ? cover.clearance[size_t(*nearest)] : 0.0f;
    const float sphere = std::sqrt(reach * reach + local * local);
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
      for (const auto chunk : touched) rebuild_casing(chunk);
    }
    if (!built || reached == 0) return 1;
    return 1 - cover.absorb * float(covered) / float(reached);
  }

  // Плита грани кожуха для проверки занятости: как у ячейки, 1 см толщины.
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
  bool mend_casing(const tile which) {
    if (!layout.casing) return false;
    const auto face = layout.casing->front[size_t(which)];
    if (face < 0 || casing[size_t(face)] || occupied(casing_plate(size_t(face)))) return false;
    casing[size_t(face)] = 1;
    rebuild_casing(size_t(face) / casing_chunk);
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

  // Новые состояния ячеек одним шагом: закрыть дыру нельзя поверх персонажа или предмета.
  bool change(const std::span<const std::pair<tile, plating>> updates, const bool check_occupancy) {
    if (check_occupancy) {
      for (const auto& [cell, next] : updates) {
        if (plate(cell) == plating::holed && next != plating::holed && occupied(cell_plate(cell))) return false;
      }
    }
    std::vector<uint32_t> touched;
    for (const auto& [cell, next] : updates) {
      if (plate(cell) == next) continue;
      const bool solid_before = plate(cell) != plating::holed, solid_after = next != plating::holed;
      put(cell, next);
      leaks_dirty = true;
      if (solid_before != solid_after) touched.push_back(layout.plating.chunk(cell));
    }
    std::ranges::sort(touched);
    touched.erase(std::unique(touched.begin(), touched.end()), touched.end());
    for (const auto chunk : touched) {
      rebuild_chunk(chunk);
    }
    return true;
  }

  // Удар: дыра в радиусе, трещины ещё на полтора шага вокруг. При постройке куски ещё не собраны.
  void stamp(const Vec3 at, const float given, const bool crack_only, const bool built) {
    std::vector<std::pair<tile, plating>> updates;
    const float radius = given * shield(at, given, Vec3::sZero(), 0, built);
    const float rim = crack_only ? radius : radius + 1.5f * layout.plating.step;
    impacts.push_back({at, rim, false});
    for (size_t i = 0; i < layout.plating.size(); ++i) {
      const auto cell = tile(i);
      const float distance = (layout.plating.centre(cell) - at).Length();
      if (distance <= radius && !crack_only) updates.push_back({cell, plating::holed});
      else if (distance <= rim && plate(cell) != plating::holed) updates.push_back({cell, plating::cracked});
    }
    if (built) {
      change(updates, false);
      return;
    }
    for (const auto& [cell, next] : updates) {
      put(cell, next);
    }
    leaks_dirty = true;
  }

  // Удар профилем: ядро с неровным краем, пояс трещин, лучи трещин вдоль шпангоутов и стрингеров.
  // Всё выводится из точки, профиля, seed и целых номеров ячеек.
  void stamp_profile(const plating_hit& hit, const bool built) {
    auto p = layout.profiles[*hit.profile];
    const auto& grid = layout.plating;
    const float step = grid.step, extent = p.extent();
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
    if (!nearest) {
      impacts.push_back({hit.at, extent, p.outward});
      return;
    }
    // Касательная рамка: e2 — вдоль лодки (стрингеры), e1 — по кольцу (шпангоуты). На переборке,
    // поперёк оси лодки, вдоль идёт вертикаль.
    const auto normal = grid.outward(*nearest);
    const auto tangent = [&](const Vec3 v, const Vec3 n) { return v - n * v.Dot(n); };
    auto e2 = tangent(Vec3::sAxisZ(), normal);
    if (e2.Length() < .3f) e2 = tangent(Vec3::sAxisY(), normal);
    e2 = e2.Normalized();
    const auto e1 = normal.Cross(e2).Normalized();
    auto run = tangent(hit.direction, normal);
    run = run.Length() > 1e-3f ? run.Normalized() : e2;
    const auto side = normal.Cross(run).Normalized();
    // Кожух берёт на себя часть удара снаружи: ядро, пояс и лучи трещин короче. Взрыв изнутри
    // (`outward`) до кожуха не доходит.
    if (!p.outward) {
      const float scale = shield(hit.at, std::max(p.core * (1 + p.wobble), step), run, p.stretch / 2, built);
      p.core *= scale;
      p.rim *= scale;
      p.ray_length *= scale;
    }
    impacts.push_back({hit.at, p.extent(), p.outward});
    const float half = p.stretch / 2;
    std::array<float, 12> amplitude{}, phase{};
    for (uint32_t k = 0; k < p.lobes; ++k) {
      amplitude[k] = (2 * unit(seed, 1, k) - 1) / std::pow(float(k + 1), .6f);
      phase[k] = 2 * pi * unit(seed, 2, k);
    }
    const auto harmonics = [&](const float angle) {
      float sum = 0;
      for (uint32_t k = 0; k < p.lobes; ++k) {
        sum += amplitude[k] * std::cos(float(k + 1) * angle + phase[k]);
      }
      return sum;
    };
    // Размах суммы по кругу: край ядра доходит ровно до ±wobble среднего радиуса.
    float span = 0;
    for (int k = 0; k < 128; ++k) {
      span = std::max(span, std::abs(harmonics(2 * pi * float(k) / 128)));
    }
    // Радиус ядра в направлении `angle`; вдоль скребка край меняется с пройденным путём.
    const auto outline = [&](const float angle, const float travel) {
      return p.core * (1 + p.wobble * (span > 0 ? harmonics(angle + travel) / span : 0.0f));
    };
    std::unordered_map<uint32_t, plating> next;
    const auto mark = [&](const tile cell, const plating state) {
      const auto it = next.find(uint32_t(cell));
      if (it != next.end()) {
        if (state == plating::holed) it->second = state;
        return;
      }
      const auto now = plate(cell);
      if (now == plating::holed || now == state) return;
      next.emplace(uint32_t(cell), state);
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
    // Лучи трещин: от края ядра наружу, шаг за шагом к соседней ячейке по ходу луча.
    std::vector<tile> around;
    for (uint32_t i = 0; i < p.rays; ++i) {
      const float angle = 2 * pi * (float(i) + .8f * unit(seed, 4, i)) / float(p.rays);
      auto heading = e1 * std::cos(angle) + e2 * std::sin(angle);
      // Луч, который держится линий набора, идёт строго по шпангоуту или стрингеру.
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
        // Луч, который не держится набора, понемногу виляет.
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
    for (const auto& [cell, state] : next) {
      updates.push_back({tile(cell), state});
    }
    std::ranges::sort(updates, {}, [](const auto& entry) { return uint32_t(entry.first); });
    if (built) {
      change(updates, false);
      return;
    }
    for (const auto& [cell, state] : updates) {
      put(cell, state);
    }
    leaks_dirty = true;
  }

  // Сварка изнутри: трещину и дыру с держащим соседом — швом, и кожух перед ячейкой заодно.
  // У целой ячейки под сорванным кожухом сварка восстанавливает только кожух.
  bool weld(const tile which) {
    const auto now = plate(which);
    if (now == plating::cracked) {
      if (!change(std::array{std::pair{which, plating::welded}}, false)) return false;
      mend_casing(which);
      return true;
    }
    if (now != plating::holed) return mend_casing(which);
    layout.plating.neighbours(which, scratch_cells);
    // Шов кладётся от края: нужна соседняя ячейка, которая держит.
    if (std::ranges::none_of(scratch_cells, [&](const tile other) { return plate(other) != plating::holed; })) return false;
    if (!change(std::array{std::pair{which, plating::welded}}, true)) return false;
    mend_casing(which);
    return true;
  }

  bool damage_cell(const tile which) {
    const auto now = plate(which);
    if (now == plating::holed) return false;
    return change(std::array{std::pair{which, now == plating::cracked ? plating::holed : plating::cracked}}, false);
  }

  void collect_leaks() {
    if (!leaks_dirty) return;
    leaks_dirty = false;
    leaks.clear();
    leak_of.clear();
    const auto& grid = layout.plating;
    std::vector<tile> queue, around;
    for (size_t i = 0; i < grid.size(); ++i) {
      const auto start = tile(i);
      const auto kind = plate(start);
      if ((kind != plating::holed && kind != plating::cracked) || leak_of.contains(uint32_t(i))) continue;
      const auto& strip = grid.strip(start);
      leak entry{{}, strip.inner, strip.outer, kind == plating::cracked, 0, 1e9f, -1e9f, Vec3::sZero(), Vec3::sZero()};
      const auto index = uint32_t(leaks.size());
      leak_of[uint32_t(i)] = index;
      queue.assign(1, start);
      while (!queue.empty()) {
        const auto cell = queue.back();
        queue.pop_back();
        entry.cells.push_back(cell);
        grid.neighbours(cell, around);
        for (const auto other : around) {
          if (plate(other) != kind || leak_of.contains(uint32_t(other))) continue;
          const auto& side = grid.strip(other);
          if (side.inner != entry.inner || side.outer != entry.outer) continue;
          leak_of[uint32_t(other)] = index;
          queue.push_back(other);
        }
      }
      for (const auto cell : entry.cells) {
        const float area = grid.area(cell);
        const float open = entry.crack ? crack_width * std::sqrt(area) : area;
        entry.area += open;
        entry.centre += grid.centre(cell) * open;
        entry.normal += grid.outward(cell) * area;
        for (const auto p : grid.corners(cell)) {
          entry.low = std::min(entry.low, p.GetY());
          entry.high = std::max(entry.high, p.GetY());
        }
      }
      entry.centre /= entry.area;
      entry.normal = entry.normal.NormalizedOr(grid.outward(entry.cells.front()));
      leaks.push_back(std::move(entry));
    }
  }

  float surface_of(const region side) const {
    if (side == region::outside) return layout.surface();
    return heads[size_t(side)];
  }

  // Проём между отсеками или наружу, через который может идти вода.
  bool flows(const doorway& door) const {
    const auto side = [&](const region r) { return r == region::outside || size_t(r) < layout.compartments.size(); };
    return door.a != door.b && side(door.a) && side(door.b);
  }

  // Напор: у отсека со свободной поверхностью — её высота. Залитый целиком отсек несжимаем:
  // его давление задают открытые соединения, как у последовательных отверстий —
  // H = Σ A²·H_j / Σ A² (равные расходы Q ~ A·√ΔH), но не ниже потолка: ниже вода уходит
  // и появляется свободная поверхность. Без открытых соединений напор — потолок.
  void compute_heads() {
    const size_t count = water.size();
    filled.assign(count, false);
    for (size_t i = 0; i < count; ++i) {
      const auto& room = layout.compartments[i];
      heads[i] = room.floor + height(region(i));
      filled[i] = water[i] >= full(i) - 1e-3f;
      if (filled[i]) heads[i] = room.top;
    }
    if (std::ranges::none_of(filled, [](const bool f) { return f; })) return;
    struct link {
      region a, b;
      float weight;
    };
    std::vector<link> links;
    for (const auto& entry : leaks) {
      links.push_back({entry.inner, entry.outer, entry.area * entry.area});
    }
    for (size_t i = 0; i < layout.patches.size(); ++i) {
      if (const auto& aperture = layout.patches[i].aperture) {
        const auto& open = aperture->stages[cracks[i]];
        const float area = open.width * open.height;
        if (area > 0) links.push_back({layout.patches[i].owner, region::outside, area * area});
      }
    }
    for (size_t i = 0; i < layout.passages.size(); ++i) {
      const auto& door = layout.passages[i];
      if (open(passage(i)) && flows(door)) links.push_back({door.a, door.b, door.area() * door.area()});
    }
    // Точное решение: для залитых отсеков Σ w·(H_i − H_j) = 0, известны море и отсеки со
    // свободной поверхностью. Отсек, чей напор вышел ниже потолка, закрепляется на потолке, и
    // система решается заново. Слабая привязка к потолку делает однозначной группу залитых
    // отсеков без выхода наружу: её напор — потолок.
    std::vector<int> unknown(count, -1);
    std::vector<size_t> rooms;
    for (size_t i = 0; i < count; ++i) {
      if (filled[i]) rooms.push_back(i);
    }
    float largest = 0;
    for (const auto& l : links) {
      largest = std::max(largest, l.weight);
    }
    const double anchor = 1e-9 * std::max(double(largest), 1e-12);
    for (size_t round = 0; round <= rooms.size() && !rooms.empty(); ++round) {
      const size_t n = rooms.size();
      std::ranges::fill(unknown, -1);
      for (size_t k = 0; k < n; ++k) {
        unknown[rooms[k]] = int(k);
      }
      std::vector<double> matrix(n * n, 0.0), rhs(n, 0.0);
      for (size_t k = 0; k < n; ++k) {
        matrix[k * n + k] = anchor;
        rhs[k] = anchor * layout.compartments[rooms[k]].top;
      }
      const auto known = [&](const region r) { return r == region::outside ? double(layout.surface()) : double(heads[size_t(r)]); };
      const auto add = [&](const region self, const region other, const double w) {
        if (self == region::outside || unknown[size_t(self)] < 0 || self == other) return;
        const auto k = size_t(unknown[size_t(self)]);
        matrix[k * n + k] += w;
        if (other != region::outside && unknown[size_t(other)] >= 0) matrix[k * n + size_t(unknown[size_t(other)])] -= w;
        else rhs[k] += w * known(other);
      };
      for (const auto& l : links) {
        add(l.a, l.b, l.weight);
        add(l.b, l.a, l.weight);
      }
      // Гаусс с выбором главного элемента: матрица диагонально преобладающая, но не всегда строго.
      for (size_t c = 0; c < n; ++c) {
        size_t pivot = c;
        for (size_t r = c + 1; r < n; ++r) {
          if (std::abs(matrix[r * n + c]) > std::abs(matrix[pivot * n + c])) pivot = r;
        }
        if (pivot != c) {
          for (size_t j = 0; j < n; ++j) std::swap(matrix[c * n + j], matrix[pivot * n + j]);
          std::swap(rhs[c], rhs[pivot]);
        }
        for (size_t r = c + 1; r < n; ++r) {
          const double f = matrix[r * n + c] / matrix[c * n + c];
          if (f == 0) continue;
          for (size_t j = c; j < n; ++j) matrix[r * n + j] -= f * matrix[c * n + j];
          rhs[r] -= f * rhs[c];
        }
      }
      std::vector<double> solved(n);
      for (size_t c = n; c-- > 0;) {
        double sum = rhs[c];
        for (size_t j = c + 1; j < n; ++j) sum -= matrix[c * n + j] * solved[j];
        solved[c] = sum / matrix[c * n + c];
      }
      std::vector<size_t> next;
      for (size_t k = 0; k < n; ++k) {
        const float top = layout.compartments[rooms[k]].top;
        heads[rooms[k]] = std::max(top, float(solved[k]));
        if (solved[k] >= top) next.push_back(rooms[k]);
      }
      if (next.size() == n) break;
      rooms = std::move(next);
    }
  }

  // Направление внутрь стороны `a` через проём вдоль его нормали.
  Vec3 into_a(const doorway& door) const {
    auto normal = Vec3::sZero();
    normal.SetComponent(uint32_t(door.normal), 1);
    const auto middle = [&](const compartment& room) {
      return Vec3((room.x_min + room.x_max) / 2, (room.floor + room.top) / 2, (room.z_min + room.z_max) / 2);
    };
    float side = 0;
    if (size_t(door.a) < layout.compartments.size()) side = (middle(layout.compartments[size_t(door.a)]) - door.centre).Dot(normal);
    else if (size_t(door.b) < layout.compartments.size()) side = -(middle(layout.compartments[size_t(door.b)]) - door.centre).Dot(normal);
    return side < 0 ? -normal : normal;
  }

  float full(const size_t room) const {
    const auto& area = layout.compartments[room];
    return area.volume_at(area.top - area.floor);
  }

  // Расход через отверстие по разности напоров сторон: Q = Cd·A·√(2g·|Δh|). Напор стороны —
  // глубина под её поверхностью воды в середине смоченной части. Воздух воду не держит.
  // Положительный расход — в сторону `inner`.
  struct orifice_flow {
    float flow = 0, speed = 0, middle = 0, wet = 0;
  };

  orifice_flow orifice(const region inner, const region outer, const float area, const float low, const float high) const {
    const float inside = surface_of(inner), outside = surface_of(outer);
    const float top = std::max(inside, outside);
    if (area <= 0 || top <= low) return {};
    const float wet = high > low ? std::clamp((top - low) / (high - low), 0.0f, 1.0f) : 1.0f;
    const float middle = (low + std::min(high, top)) / 2;
    const float head = std::max(0.0f, outside - middle) - std::max(0.0f, inside - middle);
    // Мёртвая зона 0,5 мм: напор залитого отсека — средневзвешенное около 100 м, и ошибка
    // округления float иначе даёт вечный ручеёк.
    if (std::abs(head) < head_dead_band) return {};
    const float speed = layout.discharge * std::sqrt(2 * gravity_acceleration * std::abs(head));
    return {std::copysign(area * wet * speed, head), speed, middle, wet};
  }

  // Сколько можно перелить за шаг, не перескочив выравнивание уровней.
  float equalize(const region from, const region to) const {
    // У залитого целиком отсека напор задают соединения, а объём ограничивает масштаб
    // «принять не больше свободного и отданного»: выравнивание уровней к нему не относится.
    const auto pressed = [&](const region r) { return r != region::outside && filled[size_t(r)]; };
    if (pressed(from) || pressed(to)) return std::numeric_limits<float>::max();
    const auto settle = [&](const size_t room, const float level) {
      const auto& area = layout.compartments[room];
      return area.volume_at(std::clamp(level - area.floor, 0.0f, area.top - area.floor));
    };
    if (to == region::outside) return water[size_t(from)] - settle(size_t(from), layout.surface());
    if (from == region::outside) return settle(size_t(to), layout.surface()) - water[size_t(to)];
    const float drop = surface_of(from) - surface_of(to);
    const auto& a = layout.compartments[size_t(from)];
    const auto& b = layout.compartments[size_t(to)];
    return std::max(0.0f, drop / (1 / a.area() + 1 / b.area()));
  }

  float inflow(const size_t i) const {
    if (!layout.patches[i].aperture) return leak_rate[cracks[i]];
    return patch_flow[i];
  }

  bool submerged(const Vec3 point) const {
    const auto where = layout.locate(point);
    if (where == region::outside) return point.GetY() < layout.surface();
    if (size_t(where) >= layout.compartments.size()) return false;
    return point.GetY() < layout.compartments[size_t(where)].floor + height(where);
  }

  void push_bodies() {
    auto& bodies = physics.GetBodyInterface();
    for (const auto body : {cargo_id, item_id}) {
      if (body.IsInvalid()) continue;
      const bool crate = body == cargo_id;
      const float pad = crate ? cargo().half.GetX() : item_radius;
      const float mass = crate ? cargo_mass : item_mass;
      const auto point = Vec3(bodies.GetCenterOfMassPosition(body));
      const auto velocity = bodies.GetLinearVelocity(body);
      auto change = Vec3::sZero();
      for (const auto& stream : jets) {
        if (stream.spray) continue;
        // Струя разгоняет тело долей своего потока импульса до скорости воды в сечении.
        if (const auto touch = contact(stream, point, point, pad)) {
          const float goal = std::min(mean_speed(stream, touch->along), body_jet_limit) - velocity.Dot(stream.axis);
          if (goal > 0) change += stream.axis * std::min(goal, stream.momentum(touch->along) * touch->share / mass * tick_seconds);
          continue;
        }
        const auto field = suction(stream, point, pad);
        if (!field) continue;
        const auto [direction, speed] = *field;
        const float goal = std::min(speed, body_jet_limit) - velocity.Dot(direction);
        if (goal <= 0) continue;
        change += direction * std::min(goal, stream.momentum() / mass * tick_seconds);
      }
      if (submerged(point)) {
        change -= velocity * std::min(1.0f, submerged_drag * tick_seconds);
        // Мелкий предмет в воде нейтрально плавуч, как рыба или банка; ящик тонет.
        if (!crate) change -= physics.GetGravity() * tick_seconds;
      }
      if (!change.IsNearZero(1e-8f)) bodies.AddLinearVelocity(body, change);
    }
  }

  // Поместится ли тело в таком положении: поворот пловца не должен вдавить его в стену.
  bool fits(const JPH::Shape* shape, const RVec3 position, const Quat rotation) const {
    JPH::CollideShapeSettings settings;
    settings.mMaxSeparationDistance = 0;
    JPH::AllHitCollisionCollector<JPH::CollideShapeCollector> hits;
    const auto transform = JPH::RMat44::sRotationTranslation(rotation, position) * JPH::Mat44::sTranslation(shape->GetCenterOfMass());
    const JPH::SpecifiedObjectLayerFilter solid(fixture_layer);
    physics.GetNarrowPhaseQuery().CollideShape(shape, Vec3::sOne(), transform, settings, position, hits, {}, solid);
    return std::ranges::none_of(hits.mHits, [](const JPH::CollideShapeResult& hit) { return hit.mPenetrationDepth > .02f; });
  }

  // Струи на человеке: сила — доля потока импульса, которую перекрывает тело; толчок — к
  // скорости воды в сечении. Пока сила меньше порога, ноги держат и толкает только её доля.
  // Первичный напор даёт силу (сбивает) и толчок `push`; установившийся поток не сбивает, а сносит
  // на `drift` с долей `settle` по состоянию человека; `pull` — затягивание к устью снаружи.
  struct crew_load {
    Vec3 force = Vec3::sZero();
    Vec3 push = Vec3::sZero();
    Vec3 drift = Vec3::sZero();
    Vec3 pull = Vec3::sZero();
  };

  crew_load load(const float settle) const {
    const auto base = Vec3(actor->GetPosition());
    // Пловец — отрезок вдоль капсулы; стоящий и присевший — вертикальный отрезок от пола.
    Vec3 a, b;
    float radius = actor_radius;
    if (swim) {
      const auto axis = actor->GetRotation() * Vec3::sAxisZ();
      a = base - axis * (swim_length / 2 - swim_radius);
      b = base + axis * (swim_length / 2 - swim_radius);
      radius = swim_radius;
    } else {
      a = base + Vec3(0, actor_radius, 0);
      b = base + Vec3(0, (low ? crouch_height : standing_height) - actor_radius, 0);
    }
    crew_load result;
    for (const auto& stream : jets) {
      if (stream.spray) continue;
      const bool surging = stream.age < layout.handling.surge_s;
      if (const auto touch = contact(stream, a, b, radius)) {
        const auto carry = stream.axis * std::min(mean_speed(stream, touch->along), crew_jet_limit);
        if (!surging) {
          result.drift += carry * settle;
          continue;
        }
        // Струя уже тела останавливается им целиком; в широком потоке тело отклоняет воду, и
        // сила — сопротивление ½·Cd·ρ·A·u², около 0,55 перехваченного потока импульса.
        result.force += stream.axis * (stream.momentum(touch->along) * touch->share * (.55f + .45f * touch->share));
        result.push += carry;
        continue;
      }
      const auto field = suction(stream, closest_on_segment(a, b, stream.mouth), radius);
      if (field) result.pull += field->first * (std::min(field->second, crew_jet_limit) * (surging ? 1.0f : settle));
    }
    for (auto* v : {&result.push, &result.drift, &result.pull}) {
      const float length = v->Length();
      if (length > crew_jet_limit) *v *= crew_jet_limit / length;
    }
    return result;
  }

  void replace_aperture(const size_t i, const std::span<const box> panels) {
    auto& old = aperture_bodies[i];
    for (const auto body : old) {
      remove(body);
    }
    old.clear();
    for (const auto& panel : panels) {
      old.push_back(add(panel));
    }
  }

  bool set_damage(const size_t i, const uint8_t next) {
    if (const auto& aperture = layout.patches[i].aperture) {
      const auto old_open = aperture->stages[cracks[i]];
      const auto new_open = aperture->stages[next];
      if (old_open.width != new_open.width || old_open.height != new_open.height) {
        const auto solid = aperture->solid(next);
        if (next < cracks[i] && std::ranges::any_of(solid, [&](const box& panel) { return occupied(panel); }))
          return false;
        replace_aperture(i, solid);
      }
    }
    cracks[i] = next;
    return true;
  }

  float fill_goal(const region chamber) const {
    const auto& room = layout.compartments[size_t(chamber)];
    // Глубина над полом камеры: до уровня моря, но не выше потолка.
    return std::clamp(layout.surface() - room.floor, 0.0f, room.top - room.floor);
  }

  bool pass(const passage which) {
    const size_t i = size_t(which);
    const auto shape = layout.passages[i].shutter();
    if (!open(which)) {
      const auto& portal = layout.passages[i];
      if (portal.interlock && open(*portal.interlock)) return false;
      if (portal.require_dry && height(*portal.require_dry) > seal_tolerance) return false;
      if (portal.require_filled && (!fill_requested || height(*portal.require_filled) < fill_goal(*portal.require_filled) - seal_tolerance))
        return false;
      if ((portal.require_dock && !latched) || (portal.require_draining && fill_requested)) return false;
      remove(shutters[i]);
      shutters[i] = {};
      return true;
    }

    if (occupied(shape)) return false;
    shutters[i] = add(shape);
    return true;
  }

  bool powered(const std::vector<device>& feed) const {
    return std::ranges::all_of(feed, [&](const device kind) {
      switch (kind) {
        case device::reactor: return reactor_on;
        case device::relay: return relay_ok;
        case device::local: return local_ok;
        default: return false;
      }
    });
  }

  const ladder_zone* ladder_under() const {
    const auto at = Vec3(actor->GetPosition()) - Vec3(0, swim ? swim_lift : 0, 0);
    const auto found = std::ranges::find_if(layout.ladders, [&](const ladder_zone& rungs) { return rungs.area.contains(at); });
    return found == layout.ladders.end() ? nullptr : &*found;
  }

  limb_pose limb_at(const limb which) const {
    limb_pose pose;
    physics.GetBodyInterface().GetPositionAndRotation(doll->GetBodyID(int(which)), pose.position, pose.rotation);
    return pose;
  }

  Vec3 raw_eye() const {
    if (mode == stance::fallen) {
      // Глаз лежащего — в голове куклы, чуть впереди её середины.
      const auto skull = limb_at(limb::head);
      return skull.position + skull.rotation * Vec3(.08f, .03f, 0);
    }
    const auto at = Vec3(actor->GetPosition());
    if (swim) return at + actor->GetRotation() * Vec3(0, .06f, head * (swim_length / 2 - .14f));
    return at + Vec3(0, low ? .84f : 1.59f, 0);
  }

  // Пол под точкой: луч вниз на `reach` по неподвижной геометрии (настил, обшивка, палуба).
  std::optional<float> floor_under(const Vec3 at, const float reach = 3) const {
    JPH::RayCastResult hit;
    const JPH::SpecifiedObjectLayerFilter solid(fixture_layer);
    if (!physics.GetNarrowPhaseQuery().CastRay({RVec3(at), Vec3(0, -reach, 0)}, hit, {}, solid)) return std::nullopt;
    return at.GetY() - reach * hit.mFraction;
  }

  // Пол под человеком; без попадания — пол отсека.
  float ground_below() const {
    const auto at = mode == stance::fallen ? limb_at(limb::pelvis).position + Vec3(0, .1f, 0) :
      Vec3(actor->GetPosition()) + Vec3(0, swim ? 0.0f : .3f, 0);
    if (const auto ground = floor_under(at)) return *ground;
    const auto where = layout.locate(at);
    return size_t(where) < layout.compartments.size() ? layout.compartments[size_t(where)].floor : at.GetY();
  }

  // Поверхность воды над точкой: море или отсек; в сухом отсеке — его пол.
  std::optional<float> surface_at(const Vec3 point) const {
    const auto where = layout.locate(point);
    if (where == region::outside) return layout.surface();
    if (size_t(where) >= layout.compartments.size()) return std::nullopt;
    return layout.compartments[size_t(where)].floor + height(where);
  }

  // Точка тела, по которой меряется давление: грудь стоящего, присевшего или куклы, центр пловца.
  Vec3 chest() const {
    if (mode == stance::fallen) return limb_at(limb::chest).position;
    const auto at = Vec3(actor->GetPosition());
    if (swim) return at;
    return at + Vec3(0, low ? .6f : 1.25f, 0);
  }

  // Поза куклы по телу человека: стоячая, присевшего (наклон вперёд, чтобы не упереться в низкий
  // потолок) или пловца (вдоль капсулы, головой вперёд). Упав, человек становится куклой в этой
  // позе, и звенья получают скорость тела.
  std::array<limb_pose, limb_count> body_pose() const {
    const auto position = Vec3(actor->GetPosition());
    const float yaw = std::atan2(-facing.GetZ(), facing.GetX());
    auto pose = standing_pose(Vec3::sZero(), yaw);
    Quat turn = Quat::sIdentity();
    Vec3 pivot = Vec3::sZero();
    if (swim) {
      turn = actor->GetRotation() * Quat::sRotation(Vec3::sAxisX(), head * pi / 2) * Quat::sRotation(Vec3::sAxisY(), yaw).Conjugated();
      pivot = Vec3(0, .9f, 0);
    } else if (low) {
      turn = Quat::sRotation(Vec3::sAxisY().Cross(facing).NormalizedOr(Vec3::sAxisZ()), 1.05f);
    }
    for (auto& part : pose) {
      part.position = position + turn * (part.position - pivot);
      part.rotation = (turn * part.rotation).Normalized();
    }
    return pose;
  }

  void fall() {
    const auto seen = raw_eye();
    const auto pose = body_pose();
    const auto root = pose[0].position;
    std::array<JPH::Mat44, limb_count> matrices;
    for (size_t i = 0; i < limb_count; ++i) {
      matrices[i] = JPH::Mat44::sRotationTranslation(pose[i].rotation, pose[i].position - root);
    }
    doll->SetPose(RVec3(root), matrices.data());
    doll->ResetWarmStart();
    const auto velocity = actor->GetLinearVelocity();
    const float base = float(actor->GetPosition().GetY());
    auto& bodies = physics.GetBodyInterface();
    for (size_t i = 0; i < limb_count; ++i) {
      const float tip = fall_tip * std::clamp((pose[i].position.GetY() - base) / 1.6f, 0.0f, 1.0f);
      bodies.SetLinearAndAngularVelocity(doll->GetBodyID(int(i)), velocity + facing * tip, Vec3::sZero());
    }
    doll->AddToPhysicsSystem(JPH::EActivation::Activate);
    mode = stance::fallen;
    swim = low = false;
    last_impact = tick;
    quiet = 0;
    core_motion = {std::pair{velocity, Vec3::sZero()}, std::pair{velocity, Vec3::sZero()}};
    eye_offset += seen - raw_eye();
    eye_tau = eye_settle;
  }

  // Вода на кукле, по звену: струя толкает долей потока, которую звено перекрывает (первичный
  // напор целиком, установившийся — долей `settle`), устье затягивает, вода держит по плотности
  // звена и тормозит. Возвращает силу первичного напора на всём теле.
  float doll_water(const float settle) {
    auto& bodies = physics.GetBodyInterface();
    const auto& shapes = limb_shapes();
    Vec3 total = Vec3::sZero();
    float surge = 0;
    for (size_t i = 0; i < limb_count; ++i) {
      const auto id = doll->GetBodyID(int(i));
      const auto& shape = shapes[i];
      const auto pose = limb_at(limb(i));
      const auto along = pose.rotation * Vec3::sAxisY();
      const float half = shape.form == limb_form::sphere ? 0.0f : shape.size.GetY();
      const float radius = shape.form == limb_form::box ? std::max(shape.size.GetX(), shape.size.GetZ()) : shape.size.GetX();
      const auto a = pose.position - along * half, b = pose.position + along * half;
      Vec3 linear, angular;
      bodies.GetLinearAndAngularVelocity(id, linear, angular);
      auto change = Vec3::sZero();
      const float reach = std::abs(along.GetY()) * half + radius;
      const auto surface = surface_at(pose.position);
      const float wet = surface ? std::clamp((*surface - (pose.position.GetY() - reach)) / (2 * reach), 0.0f, 1.0f) : 0.0f;
      for (const auto& stream : jets) {
        if (stream.spray) continue;
        const bool surging = stream.age < layout.handling.surge_s;
        const float share = surging ? 1.0f : settle;
        if (share <= 0) continue;
        // Установившийся поток сухое звено только сносит, как идущего: поднимает напор и вода.
        const auto level = surging || wet > 0 ? Vec3::sReplicate(1) : Vec3(1, 0, 1);
        if (const auto touch = contact(stream, a, b, radius)) {
          const float push = stream.momentum(touch->along) * touch->share * (.55f + .45f * touch->share);
          const auto axis = stream.axis * level;
          total += axis * (push * share);
          if (surging) surge += push;
          const float goal = std::min(mean_speed(stream, touch->along), crew_jet_limit) * share - linear.Dot(stream.axis);
          if (goal > 0) change += axis * std::min(goal, push * share / shape.mass * tick_seconds);
          continue;
        }
        const auto field = suction(stream, closest_on_segment(a, b, stream.mouth), radius);
        if (!field) continue;
        const auto [direction, speed] = *field;
        const float goal = std::min(speed, crew_jet_limit) * share - linear.Dot(direction);
        if (goal > 0) change += direction * level * std::min(goal, stream.momentum() * share / shape.mass * tick_seconds);
      }
      {
        if (wet > 0) {
          change += Vec3(0, gravity_acceleration * wet / shape.density * tick_seconds, 0);
          change -= linear * std::min(1.0f, submerged_drag * wet * tick_seconds);
          angular -= angular * std::min(1.0f, 2 * submerged_drag * wet * tick_seconds);
        }
      }
      bodies.SetLinearAndAngularVelocity(id, linear + change, angular);
    }
    force = total.Length();
    return surge;
  }

  // Покой куклы по тазу и груди: резкая смена скорости — толчок, малая скорость — спокойный шаг.
  void track_rest(const float surge) {
    if (surge > layout.knockdown) last_impact = tick;
    bool calm = true;
    for (size_t i = 0; i < core_motion.size(); ++i) {
      Vec3 linear, angular;
      physics.GetBodyInterface().GetLinearAndAngularVelocity(doll->GetBodyID(int(i)), linear, angular);
      const auto [old_linear, old_angular] = core_motion[i];
      core_motion[i] = {linear, angular};
      if ((linear - old_linear).LengthSq() > impact_linear * impact_linear ||
          (angular - old_angular).LengthSq() > impact_angular * impact_angular)
        last_impact = tick;
      calm &= linear.LengthSq() <= rest_linear * rest_linear && angular.LengthSq() <= rest_angular * rest_angular;
    }
    quiet = calm ? std::min(quiet + 1, settle_ticks) : 0;
  }

  // Встать: успокоившись, кукла ищет рядом с тазом пол, над которым вода не выше шеи, и место для
  // стоящего, а если низко — присевшего. Путь от таза к месту не должен проходить сквозь стену.
  // Лёжа на суше, таз должен быть у пола; в воде нет: держится на плаву и встаёт на дно. Над
  // глубиной кукла всплывает пловцом.
  void recover() {
    if (disabled || tick - last_impact < impact_ticks || quiet < settle_ticks || tick < next_try) return;
    // Неудачный поиск повторяется не каждый шаг: застрявшая кукла не должна стоить сотен запросов.
    next_try = tick + 6;
    const auto pelvis = limb_at(limb::pelvis).position;
    const auto& handling = layout.handling;
    const auto surface = surface_at(pelvis);
    const bool afloat = surface && pelvis.GetY() < *surface;
    const auto take = [&](const JPH::Shape* shape, const Vec3 position, const Quat rotation, const int length) {
      const auto seen = raw_eye();
      rise_from = pose_now();
      doll->RemoveFromPhysicsSystem();
      mode = stance::rising;
      rise_age = 0;
      rise_length = length;
      stalled = upright_hold = 0;
      head = 1;
      quiet = 0;
      actor->SetPosition(RVec3(position));
      actor->SetRotation(rotation);
      actor->SetShape(shape, FLT_MAX, {}, {}, {}, {}, scratch);
      actor->SetLinearVelocity(Vec3::sZero());
      actor->RefreshContacts({}, {}, {}, {}, scratch);
      swim = shape == swimming.GetPtr();
      low = shape == crouching.GetPtr();
      eye_offset += seen - raw_eye();
      eye_tau = float(length) * tick_seconds / 2.5f;
    };
    const JPH::SpecifiedObjectLayerFilter solid(fixture_layer);
    // Точки вокруг таза в том же отсеке, до которых от него не мешает стена: встать по ту
    // сторону пробоины или проёма нельзя.
    const auto room = layout.locate(pelvis);
    const auto around = [&](const auto& visit) {
      for (const float ring : rise_rings) {
        const int count = ring == 0 ? 1 : 8;
        for (int k = 0; k < count; ++k) {
          const float angle = float(k) * pi / 4;
          const auto spot = pelvis + Vec3(std::cos(angle), 0, std::sin(angle)) * ring;
          if (layout.locate(spot) != room) continue;
          JPH::RayCastResult wall;
          if (ring > 0 && physics.GetNarrowPhaseQuery().CastRay({RVec3(pelvis), spot - pelvis}, wall, {}, solid)) continue;
          if (visit(spot)) return true;
        }
      }
      return false;
    };
    const auto below = floor_under(pelvis + Vec3(0, .1f, 0));
    if (afloat && (!below || *surface - *below > handling.neck_m)) {
      // Над глубиной — пловцом: лёжа вдоль тела куклы или горизонтально по четырём сторонам,
      // опуская место по 0,1 м (всплывшую куклу прижимает к потолку). Где тесно — вертикально,
      // как присевший на плаву; поплывёт, как только двинется.
      const auto chest_at = limb_at(limb::chest).position;
      const auto way = limb_at(limb::head).position - pelvis;
      const auto flat = (way * Vec3(1, 0, 1)).NormalizedOr(facing);
      const std::array headings{way.NormalizedOr(facing), flat, Vec3(-flat.GetZ(), 0, flat.GetX()), -flat,
                                Vec3(flat.GetZ(), 0, -flat.GetX())};
      for (int drop = 0; drop <= 3; ++drop) {
        for (const auto heading : headings) {
          const auto centre = (pelvis + chest_at) * .5f - Vec3(0, .1f * float(drop), 0);
          const auto lying = Quat::sFromTo(Vec3::sAxisZ(), heading);
          if (!fits(swimming.GetPtr(), RVec3(centre), lying)) continue;
          take(swimming.GetPtr(), centre, lying, rise_quick);
          return;
        }
      }
      around([&](const Vec3 spot) {
        const auto ground = floor_under(spot + Vec3(0, .1f, 0));
        const auto feet = Vec3(spot.GetX(), std::max(pelvis.GetY() - .5f, ground ? *ground + .02f : -1e9f), spot.GetZ());
        if (!fits(crouching.GetPtr(), RVec3(feet), Quat::sIdentity())) return false;
        take(crouching.GetPtr(), feet, Quat::sIdentity(), rise_quick);
        return true;
      });
      return;
    }
    // На ноги: пол, над которым вода не выше шеи, и место для стоящего, а если низко — присевшего.
    around([&](const Vec3 spot) {
      const auto ground = floor_under(spot + Vec3(0, .1f, 0));
      if (!ground || (!afloat && pelvis.GetY() - *ground > rise_lying)) return false;
      const auto water = surface_at(spot + Vec3(0, .05f, 0));
      if (water && *water - *ground > handling.neck_m) return false;
      const auto feet = Vec3(spot.GetX(), *ground + .02f, spot.GetZ());
      for (const bool crouch : {false, true}) {
        const auto* shape = crouch ? crouching.GetPtr() : standing.GetPtr();
        if (!fits(shape, RVec3(feet), Quat::sIdentity())) continue;
        const float upright = limb_at(limb::chest).rotation.RotateAxisY().GetY();
        take(shape, feet, Quat::sIdentity(), upright > .88f ? rise_quick : rise_ticks);
        return true;
      }
      return false;
    });
  }

  std::array<limb_pose, limb_count> pose_now() const {
    std::array<limb_pose, limb_count> pose;
    for (size_t i = 0; i < limb_count; ++i) {
      pose[i] = limb_at(limb(i));
    }
    return pose;
  }

  float pressure_at(const region where, const float y) const {
    if (where != region::outside && size_t(where) >= heads.size()) return 0;
    const float h = where == region::outside ? layout.surface() : heads[size_t(where)];
    return water_density * gravity_acceleration * std::max(0.0f, h - y);
  }

  float limit() const { return suit ? layout.suits[*suit].limit : layout.bare_limit; }

  // Свободный путь струи до первой преграды (обшивка, переборка, палуба; решётку настила струя
  // проходит) и падает ли она:
  // в воздухе середина струи опускается, в воде — нет.
  void trace(jet& stream) const {
    const auto start = stream.mouth + stream.axis * .03f;
    stream.ballistic = !submerged(start);
    const auto where = layout.locate(start);
    const bool room = size_t(where) < layout.compartments.size();
    stream.floor = room ? layout.compartments[size_t(where)].floor : -1e9f;
    const float surface = where == region::outside ? layout.surface() : room ? stream.floor + height(where) : -1e9f;
    JPH::RayCastResult hit;
    const JPH::SpecifiedObjectLayerFilter solid(fixture_layer);
    const through_grating grating;
    const bool blocked = physics.GetNarrowPhaseQuery().CastRay({RVec3(start), stream.axis * jet_reach_limit}, hit, {}, solid, grating);
    stream.length = .03f + (blocked ? hit.mFraction : 1.0f) * jet_reach_limit;
    // Затопленная струя — над ней воды больше двух её радиусов — идёт до преграды, но вода
    // отсека гасит её: на пути `wet` под водой поток импульса падает в e раз на `jet_fade_m`.
    // Вышедшая из воды вверх поднимается фонтаном на остаток скорости, v²/2g.
    // Струя в воздухе или в мелком слое падает на пол и растекается тонким слоем во все
    // стороны: дальше точки падения она толкает ещё столько же и полметра, потом слой уже не
    // держит импульса. Струя вверх в воздухе поднимается на v²/2g.
    stream.fade = layout.handling.jet_fade_m;
    stream.wet = 0;
    if (surface > stream.mouth.GetY() + 2 * stream.radius) {
      const float rise = stream.axis.GetY();
      stream.wet = rise > 1e-3f ? std::min(stream.length, (surface - stream.mouth.GetY()) / rise) : stream.length;
      if (rise > .7f && stream.wet < stream.length) {
        const float left = stream.speed * std::exp(-stream.wet / stream.fade);
        stream.length = std::min(stream.length, stream.wet + left * left / (2 * gravity_acceleration) + .3f);
      }
      return;
    }
    if (stream.axis.GetY() > .7f) {
      if (stream.ballistic) stream.length = std::min(stream.length, stream.speed * stream.speed / (2 * gravity_acceleration) + .3f);
      return;
    }
    if (stream.axis.GetY() < -.7f) return;
    const float fall = std::max(0.0f, stream.mouth.GetY() - stream.floor);
    const float horizontal = std::sqrt(std::max(0.0f, 1 - stream.axis.GetY() * stream.axis.GetY()));
    const float landing = stream.speed * horizontal * std::sqrt(2 * fall / gravity_acceleration);
    stream.length = std::min(stream.length, 2 * landing + .5f);
  }

  void advance_water() {
    collect_leaks();
    compute_heads();
    jets.clear();
    struct transfer {
      region from, to;
      float volume, sign;
      float* record;
      jet stream;
    };
    std::vector<transfer> moves;
    std::vector<float> leaving(water.size()), arriving(water.size());
    // Возраст напора: с появления источника или его роста больше чем на десятую площади.
    for (auto& [key, mark] : sources) mark.seen = false;
    const auto age_of = [&](const uint64_t key, const float area) {
      const auto [found, fresh] = sources.try_emplace(key, surge_mark{area, 0, true});
      auto& mark = found->second;
      if (!fresh) {
        // Части разделённой течи наследуют один ключ: возраст растёт раз за тик.
        if (area > mark.area * 1.1f) mark = {area, 0, true};
        else if (!mark.seen) mark.age += tick_seconds;
        mark.area = std::max(mark.area, area);
      }
      mark.seen = true;
      return mark.age;
    };
    const auto plan = [&](const region inner, const region outer, const orifice_flow& f, const Vec3 mouth,
                          const Vec3 inward, const float area, const bool spray, float* record, const uint64_t key) {
      *record = 0;
      const float age = age_of(key, area);
      if (f.flow == 0) return;
      const region from = f.flow > 0 ? outer : inner, to = f.flow > 0 ? inner : outer;
      const float volume = std::min(std::abs(f.flow) * tick_seconds, equalize(from, to));
      if (volume <= 0) return;
      if (from != region::outside) leaving[size_t(from)] += volume;
      if (to != region::outside) arriving[size_t(to)] += volume;
      const float sign = f.flow > 0 ? 1.0f : -1.0f;
      jet stream{mouth, inward * sign, f.speed, .5f * std::sqrt(area * f.wet), 0, spray};
      stream.age = age;
      moves.push_back({from, to, volume, sign, record, stream});
    };
    // Старые панели без отверстия текут постоянным расходом по ступени.
    for (size_t i = 0; i < layout.patches.size(); ++i) {
      const auto& target = layout.patches[i];
      if (const auto& aperture = target.aperture) {
        const auto& open = aperture->stages[cracks[i]];
        const auto centre = aperture->inset.centre;
        const float area = open.width * open.height;
        const auto f = orifice(target.owner, region::outside, area, centre.GetY() - open.height / 2, centre.GetY() + open.height / 2);
        plan(target.owner, region::outside, f, Vec3(centre.GetX(), f.middle, centre.GetZ()), Vec3(aperture->inward_x, 0, 0),
             area, false, &patch_flow[i], (uint64_t(2) << 32) | i);
        continue;
      }
      const size_t room = size_t(target.owner);
      const auto& space = layout.compartments[room];
      const auto capacity = space.volume_at(std::clamp(layout.surface() - space.floor, 0.0f, space.top - space.floor));
      patch_flow[i] = leak_rate[cracks[i]];
      if (water[room] < capacity) water[room] = std::min(capacity, water[room] + patch_flow[i] * tick_seconds);
    }
    for (auto& entry : leaks) {
      const auto f = orifice(entry.inner, entry.outer, entry.area, entry.low, entry.high);
      auto mouth = entry.centre;
      if (entry.high - entry.low > .05f) mouth.SetY(f.middle);
      plan(entry.inner, entry.outer, f, mouth, -entry.normal, entry.area, entry.crack, &entry.flow,
           (uint64_t(entry.crack ? 4 : 3) << 32) | leak_identity(entry));
    }
    // Ячейки течей этого тика с их ключами: по ним следующий тик узнаёт ту же течь.
    std::vector<leak_key> next_keys;
    for (const auto& entry : leaks) {
      const auto key = leak_identity(entry);
      for (const auto cell : entry.cells) next_keys.push_back({uint32_t(cell), key, entry.crack});
    }
    std::ranges::sort(next_keys, {}, &leak_key::cell);
    leak_keys = std::move(next_keys);
    // Открытый проём — отверстие размером с проём: тот же закон и та же струя. Закрытый держит воду.
    for (size_t i = 0; i < layout.passages.size(); ++i) {
      door_flows[i] = 0;
      const auto& door = layout.passages[i];
      if (!open(passage(i)) || !flows(door)) continue;
      const auto f = orifice(door.a, door.b, door.area(), door.sill(), door.lintel());
      auto mouth = door.centre;
      if (door.normal != axis::y) mouth.SetY(f.middle);
      plan(door.a, door.b, f, mouth, into_a(door), door.area(), false, &door_flows[i], (uint64_t(1) << 32) | i);
    }
    std::erase_if(sources, [](const auto& entry) { return !entry.second.seen; });
    // Отсек отдаёт не больше, чем в нём есть, и принимает не больше свободного объёма и того,
    // что сам отдаёт: залитый целиком отсек пропускает воду насквозь, но не копит.
    std::vector<std::pair<float, float>> scales(water.size(), {1.0f, 1.0f});
    for (size_t i = 0; i < water.size(); ++i) {
      auto& [give, take] = scales[i];
      if (leaving[i] > 0) give = std::clamp(water[i] / leaving[i], 0.0f, 1.0f);
      if (arriving[i] > 0) take = std::clamp((full(i) - water[i] + leaving[i] * give) / arriving[i], 0.0f, 1.0f);
    }
    for (auto& move : moves) {
      const float give = move.from == region::outside ? 1.0f : scales[size_t(move.from)].first;
      const float take = move.to == region::outside ? 1.0f : scales[size_t(move.to)].second;
      const float volume = move.volume * std::min(give, take);
      if (move.from != region::outside) water[size_t(move.from)] -= volume;
      if (move.to != region::outside) water[size_t(move.to)] += volume;
      *move.record = move.sign * volume / tick_seconds;
      if (volume <= 0) continue;
      move.stream.flow = volume / tick_seconds;
      if (!move.stream.spray) trace(move.stream);
      jets.push_back(move.stream);
    }
    for (auto& volume : water) {
      volume = std::max(0.0f, volume);
    }
    if (layout.pump && pump_on && powered(layout.pump_power)) {
      auto& volume = water[size_t(layout.pump->source)];
      volume = std::max(0.0f, volume - layout.pump->rate * tick_seconds);
    }
    const auto cycle = [&](const std::optional<lock_cycle>& lock, const bool fill) {
      if (!lock || open(lock->inner) || open(lock->outer)) return;
      const auto i = size_t(lock->chamber);
      const float goal = fill ? layout.compartments[i].volume_at(fill_goal(lock->chamber)) : 0.0f;
      water[i] += std::clamp(goal - water[i], -lock->rate * tick_seconds, lock->rate * tick_seconds);
    };
    cycle(layout.wet_lock, fill_requested);
    cycle(layout.dock_lock, false);
    for (size_t i = 0; i < water.size(); ++i) {
      water[i] = std::min(water[i], full(i));
    }
  }

};

lab::lab(const boat_layout& layout) : data(std::make_unique<world>(layout)) {}
lab::~lab() = default;

void lab::step(const controls& input) {
  auto& w = *data;
  ++w.tick;
  w.advance_water();
  w.tear_panels();
  // Давление сверх предела костюма дольше полсекунды выводит человека из строя.
  const auto body_at = w.chest();
  if (w.pressure_at(w.layout.locate(body_at), body_at.GetY()) > w.limit()) {
    w.exposure += tick_seconds;
    if (w.exposure > .5f) w.disabled = true;
  } else {
    w.exposure = 0;
  }
  if (optic_ready())
    w.heading += std::clamp(w.desired_heading - w.heading, -.016f, .016f);

  const auto gravity = w.physics.GetGravity();
  const auto& handling = w.layout.handling;
  const auto place = w.layout.locate(feet());
  const bool in_room = size_t(place) < w.layout.compartments.size();
  const float water = w.height(place);
  const float floor = in_room ? w.layout.compartments[size_t(place)].floor : 0.0f;
  // Глубина — над полом под человеком, а не над ногами: у лежащего пловца «ноги» ниже пола.
  const float ground = w.ground_below();
  const float depth = water > 0 ? std::max(0.0f, floor + water - ground) : 0.0f;
  const bool ladder = on_ladder();
  // Плывут, когда вода выше шеи; ниже идут по дну, тем медленнее и устойчивее, чем глубже.
  w.wet = depth > (w.wet ? handling.neck_m - .15f : handling.neck_m);
  const float immersion = std::clamp(depth / handling.neck_m, 0.0f, 1.0f);
  // Установившийся поток сносит долей по состоянию: сухо, по шею, вплавь; почти полный отсек —
  // уже часть моря и не сносит.
  float settle = w.swim ? handling.swimming_f : std::lerp(handling.dry_f, handling.neck_f, immersion);
  if (in_room && w.water[size_t(place)] >= handling.open_sea_p / 100 * w.full(size_t(place))) settle = 0;
  w.eye_offset *= std::exp(-tick_seconds / w.eye_tau);
  const auto advance_physics = [&] {
    const auto result = w.physics.Update(tick_seconds, 1, &w.scratch, &w.jobs);
    if (result != JPH::EPhysicsUpdateError::None)
      utils::error{}("PHY05: Jolt update flags {} at tick {}", uint32_t(result), w.tick);
  };
  // Кукла: вода и удары двигают звенья; успокоившись, человек встаёт или всплывает пловцом.
  const auto lie = [&] {
    const float surge = w.doll_water(settle);
    advance_physics();
    w.track_rest(surge);
    w.recover();
  };
  if (w.mode == world::stance::fallen) {
    lie();
    return;
  }
  // Первичный напор сильнее порога сбивает с ног: человек падает куклой. Выведенный из строя
  // давлением падает так же и уже не встаёт; упасть можно и самому.
  const auto loads = w.load(settle);
  w.force = loads.force.Length();
  if (w.force > w.layout.knockdown || w.disabled || (input.fall && !ladder)) {
    // На шаге падения сила — та, что сбила с ног; дальше — сила на звеньях.
    const float knocked_by = w.force;
    w.fall();
    lie();
    w.force = knocked_by;
    return;
  }
  // Встающий шаг набирает постепенно, как в PHY03.
  float rising = 1;
  if (w.mode == world::stance::rising) {
    rising = float(w.rise_age) / float(w.rise_length);
    if (++w.rise_age >= w.rise_length) {
      w.mode = world::stance::upright;
      w.eye_tau = eye_settle;
    }
  }
  const Vec3 motion = input.motion;
  const Vec3 direction = motion.LengthSq() > 1 ? motion.Normalized() : motion;
  if (const auto flat = direction * Vec3(1, 0, 1); flat.LengthSq() > .01f) w.facing = flat.Normalized();

  // В воде человек ложится: капсула вдоль хода. Вышел из воды — снова присел.
  const auto body = [&](const JPH::Shape* shape, const Vec3 shift, const Quat rotation) {
    const auto position = w.actor->GetPosition();
    const auto turn = w.actor->GetRotation();
    const auto seen = w.raw_eye();
    w.actor->SetPosition(position + RVec3(shift));
    w.actor->SetRotation(rotation);
    if (w.actor->SetShape(shape, .041f, {}, {}, w.passing, {}, w.scratch)) {
      // Тело сменилось мгновенно, взгляд — нет: смещение глаза гаснет за несколько кадров.
      w.eye_offset += seen - w.raw_eye();
      return true;
    }
    w.actor->SetPosition(position);
    w.actor->SetRotation(turn);
    return false;
  };
  // В воде человек ложится, когда плывёт и тело помещается вдоль хода; упёршись лёжа или в
  // тесноте (камера шлюза уже роста), держится вертикально, как присевший.
  const bool moving = direction.LengthSq() > .01f;
  if (w.upright_hold > 0) --w.upright_hold;
  if (w.wet && !w.swim && !ladder && moving && w.upright_hold == 0) {
    // Ложится у поверхности: центр тела на 0,2 м под водой, если над водой есть воздух; в залитом
    // доверху отсеке — там же, где был.
    const auto lying = Quat::sFromTo(Vec3::sAxisZ(), direction.Normalized());
    const bool air = in_room && floor + water < w.layout.compartments[size_t(place)].top - .3f;
    const float near_surface = air ? std::max(swim_lift, depth - .2f - (float(w.actor->GetPosition().GetY()) - ground)) : swim_lift;
    if (body(w.swimming.GetPtr(), Vec3(0, near_surface, 0), lying) || body(w.swimming.GetPtr(), Vec3(0, swim_lift, 0), lying)) {
      w.swim = true;
      w.head = 1;
      w.stalled = 0;
    }
  } else if (w.swim && (!w.wet || w.stalled > 15) &&
             body(w.crouching.GetPtr(), Vec3(0, ground + .01f - float(w.actor->GetPosition().GetY()), 0), Quat::sIdentity())) {
    if (w.wet) w.upright_hold = 45;
    w.swim = false;
    w.low = true;
  }
  if (w.swim && moving) {
    const auto current = w.actor->GetRotation();
    const auto axis = current * Vec3::sAxisZ();
    if (axis.Dot(direction) * w.head < 0) w.head = -w.head;
    const auto goal = Quat::sFromTo(Vec3::sAxisZ(), direction.Normalized() * w.head);
    const float cosine = std::min(1.0f, std::abs(current.Dot(goal)));
    const float angle = 2 * std::acos(cosine);
    if (angle > 1e-3f) {
      const auto next = current.SLERP(goal, std::min(1.0f, swim_turn * tick_seconds / angle)).Normalized();
      if (w.fits(w.swimming.GetPtr(), w.actor->GetPosition(), next)) w.actor->SetRotation(next);
    }
  } else if (!w.swim && input.crouch != w.low) {
    const auto seen = w.raw_eye();
    if (w.actor->SetShape(input.crouch ? w.crouching.GetPtr() : w.standing.GetPtr(), .041f, {}, {}, w.passing, {}, w.scratch)) {
      w.low = input.crouch;
      w.eye_offset += seen - w.raw_eye();
    }
  }
  const float walking = w.low ? 1.55f : 3.0f;
  const float speed = rising * (w.wet ? 1.5f : std::lerp(walking, std::min(walking, handling.neck_mps), immersion));
  auto velocity = direction * speed;
  if (ladder) velocity = direction * 1.65f;
  // Флаг `ladder` взят до смены позы: пловец мог присесть и выйти из коробки лестницы.
  if (const auto* zone = ladder ? w.ladder_under() : nullptr; zone && feet().GetY() >= zone->stop)
    velocity.SetY(std::min(0.0f, velocity.GetY()));
  // Своя вертикальная скорость — прыжок и падение — хранится отдельно от того, что добавляет
  // вода: иначе снос копится от шага к шагу и держит человека у потолка.
  const bool on_ground = w.actor->GetGroundState() == JPH::CharacterBase::EGroundState::OnGround;
  if (w.wet || ladder) {
    w.climb = 0;
  } else {
    w.climb = on_ground ? 0.0f : w.climb + gravity.GetY() * tick_seconds;
    // Прыжок с опоры: выбраться на кромку настила или ступеньку; в воде по шею — вдвое ниже.
    if (input.jump && on_ground && w.mode == world::stance::upright)
      w.climb = jump_speed * std::lerp(1.0f, .5f, immersion);
    velocity.SetY(w.climb);
  }
  const float hold = std::min(1.0f, w.force / w.layout.knockdown);
  auto stream = loads.push * hold + loads.drift + loads.pull;
  // Стоящего и идущего поток толкает только вбок: поднять его может лишь напор, который сбивает
  // с ног, и тогда он кукла. Вверх и вниз вода несёт только плывущего.
  if (!w.wet) stream = stream * Vec3(1, 0, 1);
  auto total = velocity + stream;
  // Несбитый цепляется руками за проём и стены и продвигается по своему ходу хотя бы на `grip`.
  // Идущему вверх и вниз руки не помогают: иначе с зажатым подъёмом он взлетал бы в воздух.
  const auto course = w.wet || ladder ? direction : direction * Vec3(1, 0, 1);
  if (course.LengthSq() > .01f && handling.grip_mps > 0) {
    const auto way = course.Normalized();
    const float need = std::min(handling.grip_mps, speed) * std::min(1.0f, course.Length());
    const float along = total.Dot(way);
    if (along < need) total += way * (need - along);
  }
  w.actor->SetLinearVelocity(total);
  w.push_bodies();
  JPH::CharacterVirtual::ExtendedUpdateSettings step;
  // На подвижное тело (ящик) не зашагивают — его толкают, а забраться можно прыжком: шаг
  // выключен, пока ящик в пределах шага от капсулы.
  const bool pushing = [&] {
    if (w.cargo_id.IsInvalid()) return false;
    JPH::AABox reach = w.physics.GetBodyInterface().GetTransformedShape(w.cargo_id).GetWorldSpaceBounds();
    reach.ExpandBy(Vec3::sReplicate(actor_radius + .15f));
    const auto feet = Vec3(w.actor->GetPosition());
    return reach.Contains(feet + Vec3(0, .1f, 0)) || reach.Contains(feet + Vec3(0, step_up, 0));
  }();
  const bool walking_floor = !w.wet && !ladder && !w.swim && !pushing && w.mode == world::stance::upright;
  step.mWalkStairsStepUp = walking_floor ? Vec3(0, w.low ? low_step_up : step_up, 0) : Vec3::sZero();
  step.mStickToFloorStepDown = w.wet || ladder ? Vec3::sZero() : Vec3(0, -.18f, 0);
  const auto before = Vec3(w.actor->GetPosition());
  w.actor->ExtendedUpdate(tick_seconds, w.wet || ladder ? Vec3::sZero() : gravity, step, {}, {}, w.passing, {}, w.scratch);
  // Упёрся головой — подъём кончился.
  if (w.climb > 0) w.climb = std::min(w.climb, std::max(0.0f, w.actor->GetLinearVelocity().GetY()));
  if (w.swim && moving) {
    const float moved = (Vec3(w.actor->GetPosition()) - before).Length();
    w.stalled = moved < .2f * speed * direction.Length() * tick_seconds ? w.stalled + 1 : 0;
  } else {
    w.stalled = 0;
  }
  advance_physics();
}

void lab::strike(const Vec3 at, const float radius) {
  data->stamp(at, radius, false, true);
}

void lab::strike(const Vec3 at, const size_t profile, const uint32_t seed, const Vec3 direction) {
  if (profile >= data->layout.profiles.size())
    utils::error{}("PHY05: impact profile {} is outside the {} declared profiles", profile, data->layout.profiles.size());
  plating_hit hit;
  hit.at = at;
  hit.profile = profile;
  hit.seed = seed;
  hit.direction = direction;
  data->stamp_profile(hit, true);
}

std::span<const impact_record> lab::impacts() const { return data->impacts; }

namespace {
// Номер из публичного вызова вне таблицы — ошибка вызывающего: называем таблицу и её размер.
template <typename table_type>
const auto& checked_at(const table_type& table, const size_t index, const std::string_view what) {
  if (index >= table.size()) utils::error{}("PHY05: {} {} is out of range, the layout has {}", what, index, table.size());
  return table[index];
}
}  // namespace

bool lab::casing_intact(const size_t face) const { return checked_at(data->casing, face, "casing face") != 0; }
size_t lab::casing_torn() const { return size_t(std::ranges::count(data->casing, uint8_t(0))); }

std::optional<float> lab::ray(const Vec3 from, const Vec3 to) const {
  JPH::RayCastResult hit;
  const JPH::SpecifiedObjectLayerFilter solid(fixture_layer);
  if (!data->physics.GetNarrowPhaseQuery().CastRay({RVec3(from), to - from}, hit, {}, solid)) return std::nullopt;
  return hit.mFraction * (to - from).Length();
}

bool lab::operated(const target item, const action operation) {
  auto& w = *data;
  if (w.disabled || w.mode != world::stance::upright) return false;
  if (item.kind == target_kind::tile) {
    if (item.index >= w.layout.plating.size()) return false;
    if (operation == action::damage) return w.damage_cell(tile(item.index));
    if (operation == action::repair) return w.weld(tile(item.index));
    if (operation == action::cut) return w.cut(tile(item.index));
    return false;
  }
  if (item.kind == target_kind::panel)
    return item.index < w.panels.size() && operation == action::use && w.turn_panel(item.index);
  if (item.kind == target_kind::door)
    return item.index < w.layout.passages.size() && operation == action::use && w.pass(passage(item.index));
  if (item.kind == target_kind::hull) {
    if (item.index >= w.cracks.size()) return false;
    const auto value = w.cracks[item.index];
    if (operation == action::damage && value < last_damage_stage) return w.set_damage(item.index, value + 1);
    if (operation == action::repair && value > 0) return w.set_damage(item.index, value - 1);
    return false;
  }

  const auto fault = [&](bool& working) {
    // Устройство ломают ударом и чинят; резак его не трогает.
    if ((operation != action::damage && operation != action::repair) || (operation == action::repair) == working) return false;
    working = operation == action::repair;
    return true;
  };
  const auto toggle = [&](bool& active) {
    if (operation != action::use) return false;
    active = !active;
    return true;
  };
  if (item.index >= w.layout.devices.size() || !w.layout.devices[item.index]) return false;
  switch (device(item.index)) {
    case device::reactor: return toggle(w.reactor_on);
    case device::relay: return fault(w.relay_ok);
    case device::local: return fault(w.local_ok);
    case device::pump: return toggle(w.pump_on);
    case device::dock:
      if (!w.layout.dock_lock || w.open(w.layout.dock_lock->outer) ||
          location() == w.layout.passages[size_t(w.layout.dock_lock->outer)].b) return false;
      return toggle(w.latched);
    case device::dive_cycle:
      if (!w.layout.wet_lock || w.open(w.layout.wet_lock->inner) || w.open(w.layout.wet_lock->outer)) return false;
      return toggle(w.fill_requested);
    case device::light:
      return optic_ready() && toggle(w.lamp_on);
    case device::head: return fault(w.head_ok);
    case device::optics: return operation == action::use && optic_ready();
    case device::count: break;
  }
  return false;
}

std::optional<target> lab::aim(const Vec3 eye, const Vec3 direction, const bool tool) const {
  constexpr float reach = 2.35f;
  // Руки упираются во всё, инструмент по обшивке — во всё, кроме настила.
  JPH::RayCastResult hit, tool_hit;
  const auto& query = data->physics.GetNarrowPhaseQuery();
  const not_doll own;
  const bool blocked = query.CastRay({RVec3(eye), direction * reach}, hit, {}, own);
  const through_decking skip(data->decking);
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
  const auto& layout = data->layout;
  for (size_t i = 0; i < layout.devices.size(); ++i) {
    if (layout.devices[i]) test({target_kind::device, uint8_t(i)}, device_marker(device(i)), .02f);
  }
  for (size_t i = 0; i < layout.patches.size(); ++i) {
    test({target_kind::hull, uint8_t(i)}, layout.patches[i].panel, .04f);
  }
  for (size_t i = 0; i < layout.passages.size(); ++i) {
    test({target_kind::door, uint8_t(i)}, layout.passages[i].shutter(), .02f);
  }
  const auto& bodies = data->physics.GetBodyInterface();
  // Секция настила — цель для рук: лежащая или поднятая по попаданию луча, сорванная — по проёму.
  if (!tool) {
    if (blocked && (bodies.GetUserData(hit.mBodyID) & panel_marker) != 0 && hit.mFraction * reach < best) {
      best = hit.mFraction * reach;
      result = target{target_kind::panel, uint32_t(bodies.GetUserData(hit.mBodyID) & ~panel_marker)};
    }
    for (size_t i = 0; i < layout.panels.size(); ++i) {
      if (data->panels[i] != panel_state::torn || std::abs(direction.GetY()) < 1e-4f) continue;
      const float distance = (layout.panels[i].contour.front().GetY() - eye.GetY()) / direction.GetY();
      if (distance <= 0 || distance >= best || (blocked && distance > hit.mFraction * reach + .12f)) continue;
      if (!layout.panels[i].covers(eye + direction * distance)) continue;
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
  if (cell_blocked && (bodies.GetUserData(cell_hit.mBodyID) & chunk_marker) != 0) {
    const auto shape = bodies.GetShape(cell_hit.mBodyID);
    const auto* mesh = static_cast<const JPH::MeshShape*>(shape.GetPtr());
    const auto first = tile(mesh->GetTriangleUserData(cell_hit.mSubShapeID2));
    auto cell = layout.plating.in_row(first, eye + direction * (cell_hit.mFraction * reach));
    // На границе прогона проекция может попасть в соседнюю дыру: тогда берётся ближайшая целая к началу.
    if (uint32_t(cell) < uint32_t(first)) cell = first;
    while (data->plate(cell) == plating::holed && uint32_t(cell) > uint32_t(first)) cell = tile(uint32_t(cell) - 1);
    consider_cell(cell, cell_hit.mFraction * reach);
  }
  data->collect_leaks();
  for (const auto& entry : data->leaks) {
    if (entry.crack) continue;
    for (const auto cell : entry.cells) {
      const auto k = layout.plating.corners(cell);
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
        // Допуск: луч в центр ячейки идёт по общей диагонали двух треугольников, и округление
        // иначе выбрасывает его из обоих.
        constexpr float edge = 1e-4f;
        if (u >= -edge && v >= -edge && u + v <= 1 + edge && t > 0 && t <= reach) consider_cell(cell, t);
      }
    }
  }
  return result;
}

void lab::set_optic_heading(const float heading) {
  data->desired_heading = std::clamp(heading, -pi * .7f, pi * .7f);
}

void lab::toss(const Vec3 from, const Vec3 velocity, const bool cargo) {
  const auto body = cargo ? data->cargo_id : data->item_id;
  if (body.IsInvalid()) utils::error{}("PHY05 '{}': the layout has no loose item to toss", data->layout.name);
  auto& bodies = data->physics.GetBodyInterface();
  bodies.SetPositionAndRotation(body, RVec3(from), Quat::sIdentity(), JPH::EActivation::Activate);
  bodies.SetLinearAndAngularVelocity(body, velocity, Vec3::sZero());
}

std::span<const box> lab::fixtures() const { return data->layout.fixtures; }
Vec3 lab::feet() const {
  // У куклы «ноги» — под тазом: по ним находят отсек и палубу.
  if (data->mode == world::stance::fallen) return data->limb_at(limb::pelvis).position - Vec3(0, .1f, 0);
  return Vec3(data->actor->GetPosition()) - Vec3(0, data->swim ? swim_lift : 0, 0);
}
Vec3 lab::eye() const { return data->raw_eye() + data->eye_offset; }
bool lab::swimming() const { return data->swim; }
float lab::pressure(const region where, const float y) const { return data->pressure_at(where, y); }
float lab::head(const region where) const {
  return where == region::outside ? data->layout.surface() : checked_at(data->heads, size_t(where), "compartment");
}
float lab::door_difference(const passage which) const {
  const auto& door = checked_at(data->layout.passages, size_t(which), "passage");
  return data->pressure_at(door.a, door.sill()) - data->pressure_at(door.b, door.sill());
}
float lab::door_flow(const passage which) const { return checked_at(data->door_flows, size_t(which), "passage"); }
void lab::wear(const std::optional<size_t> suit) {
  if (suit && *suit >= data->layout.suits.size())
    utils::error{}("PHY05: suit {} is not declared, the layout has {}", *suit, data->layout.suits.size());
  data->suit = suit;
}
std::optional<size_t> lab::suit() const { return data->suit; }
float lab::ambient() const {
  const auto at = data->chest();
  return data->pressure_at(data->layout.locate(at), at.GetY());
}
float lab::pressure_limit() const { return data->limit(); }
bool lab::incapacitated() const { return data->disabled; }

bool lab::knocked_down() const { return data->mode != world::stance::upright; }
bool lab::ragdoll() const { return data->mode == world::stance::fallen; }

std::vector<box> lab::doll() const {
  const auto& w = *data;
  if (w.mode == world::stance::upright) return {};
  auto pose = w.mode == world::stance::fallen ? w.pose_now() : w.body_pose();
  if (w.mode == world::stance::rising) {
    const float blend = smoothstep(float(w.rise_age) / float(w.rise_length));
    for (size_t i = 0; i < limb_count; ++i) {
      pose[i] = {w.rise_from[i].position + (pose[i].position - w.rise_from[i].position) * blend,
                 w.rise_from[i].rotation.SLERP(pose[i].rotation, blend).Normalized()};
    }
  }
  // Цвета — как у куклы PHY03: одежда, кожа, брюки.
  constexpr uint32_t cloth = 0x427d9c, skin = 0xe7a978, leg = 0x344956;
  constexpr std::array<uint32_t, limb_count> paint{leg, cloth, skin, cloth, skin, cloth, skin, leg, leg, leg, leg};
  std::vector<box> parts;
  parts.reserve(limb_count);
  for (size_t i = 0; i < limb_count; ++i) {
    const auto& shape = limb_shapes()[i];
    const float r = shape.size.GetX();
    const auto half = shape.form == limb_form::box ? shape.size :
      shape.form == limb_form::sphere ? Vec3::sReplicate(r) : Vec3(r, shape.size.GetY() + r, r);
    parts.push_back({pose[i].position, half, paint[i], pose[i].rotation});
  }
  return parts;
}

float lab::jet_force() const { return data->force; }
Quat lab::body_rotation() const { return data->actor->GetRotation(); }
panel_state lab::panel(const size_t which) const { return checked_at(data->panels, which, "deck panel"); }
lab::collision_stats lab::plating_collision() const {
  collision_stats result;
  const auto& bodies = data->physics.GetBodyInterface();
  for (const auto body : data->chunk_bodies) {
    if (body.IsInvalid()) continue;
    const auto stats = bodies.GetShape(body)->GetStats();
    ++result.bodies;
    result.triangles += stats.mNumTriangles;
    result.bytes += stats.mSizeBytes + sizeof(JPH::Body);
  }
  return result;
}
box lab::cargo() const {
  auto shape = world::cargo();
  const auto& bodies = data->physics.GetBodyInterface();
  shape.centre = Vec3(bodies.GetPosition(data->cargo_id));
  shape.rotation = bodies.GetRotation(data->cargo_id);
  return shape;
}
std::optional<box> lab::item() const {
  if (data->item_id.IsInvalid()) return std::nullopt;
  const auto& bodies = data->physics.GetBodyInterface();
  return box{Vec3(bodies.GetPosition(data->item_id)), Vec3::sReplicate(item_radius), 0xd8c25a, bodies.GetRotation(data->item_id)};
}
box lab::hull_marker(const patch which) const {
  auto shape = checked_at(data->layout.patches, size_t(which), "hull patch").panel;
  if (const auto stage = damage(which)) shape.rgb = damage_colors[stage];
  return shape;
}
box lab::device_marker(const device which) const {
  const auto& entry = checked_at(data->layout.devices, size_t(which), "device");
  if (!entry) utils::error{}("PHY05: device {} is not declared in layout '{}'", size_t(which), data->layout.name);
  auto mark = entry->model;
  if (which == device::head) mark.rotation = Quat::sRotation(Vec3::sAxisY(), -optic_heading());
  return mark;
}
bool lab::crouched() const { return data->low; }
bool lab::grounded() const {
  return data->mode != world::stance::fallen && data->actor->GetGroundState() == JPH::CharacterBase::EGroundState::OnGround;
}
bool lab::immersed() const { return data->wet; }
bool lab::on_ladder() const { return data->mode != world::stance::fallen && data->ladder_under(); }
region lab::location() const { return data->layout.locate(feet()); }
bool lab::opened(const passage which) const { return data->open(which); }
bool lab::docked() const { return data->latched; }
bool lab::filling() const { return data->fill_requested; }
bool lab::running(const device which) const {
  switch (which) {
    case device::reactor: return data->reactor_on;
    case device::relay: return data->reactor_on && data->relay_ok;
    case device::local: return data->reactor_on && data->local_ok;
    case device::pump: return data->layout.pump && data->powered(data->layout.pump_power) && data->pump_on;
    case device::dock: return docked();
    case device::dive_cycle: return filling();
    case device::optics: case device::head: return optic_ready();
    case device::light: return light();
    case device::count: break;
  }
  return false;
}
bool lab::needs_repair(const device which) const {
  switch (which) {
    case device::relay: return !data->relay_ok;
    case device::local: return !data->local_ok;
    case device::head: return !data->head_ok;
    default: return false;
  }
}

bool lab::optic_ready() const { return data->layout.devices[size_t(device::head)] && data->layout.devices[size_t(device::optics)] &&
  data->powered(data->layout.optic_power) && data->head_ok; }
bool lab::light() const { return optic_ready() && data->lamp_on; }
float lab::optic_heading() const { return data->heading; }
Vec3 lab::optic_pivot() const { return device_marker(device::head).centre; }
float lab::level(const region where) const { return data->height(where); }
uint8_t lab::damage(const patch which) const { return checked_at(data->cracks, size_t(which), "hull patch"); }
float lab::inflow(const patch which) const {
  checked_at(data->layout.patches, size_t(which), "hull patch");
  return data->inflow(size_t(which));
}
plating lab::state(const tile which) const { return data->plate(which); }
float lab::inflow(const tile which) const {
  data->collect_leaks();
  const auto found = data->leak_of.find(uint32_t(which));
  return found == data->leak_of.end() ? 0.0f : data->leaks[found->second].flow;
}
std::span<const hull_leak> lab::leaks() const {
  data->collect_leaks();
  return data->leaks;
}
size_t lab::open_cells() const {
  data->collect_leaks();
  size_t count = 0;
  for (const auto& entry : data->leaks) {
    if (!entry.crack) count += entry.cells.size();
  }
  return count;
}
std::span<const jet> lab::jets() const { return data->jets; }
uint64_t lab::tick() const { return data->tick; }

void verify_layout(const boat_layout& layout) {
  lab simulation(layout);
  for (int tick = 0; tick < 60; ++tick) {
    simulation.step();
  }
  const auto spawn_room = layout.locate(layout.spawn);
  if (!simulation.grounded() || simulation.location() != spawn_room)
    utils::error{}("PHY05 '{}': standing spawn did not settle on a floor in '{}'", layout.name, layout.region_name(spawn_room));

  size_t openings = 0;
  if (layout.imported_shell) {
    for (const auto& door : layout.passages) {
      if (door.a == door.b) continue;
      const auto centre = door.shutter().centre;
      auto offset = Vec3::sZero();
      offset.SetComponent(uint32_t(door.normal), .18f);
      const auto a = layout.locate(centre - offset);
      const auto b = layout.locate(centre + offset);
      if (!((a == door.a && b == door.b) || (a == door.b && b == door.a)))
        utils::error{}("PHY05 '{}': opening '{}' touches '{}' and '{}', expected '{}' and '{}'",
          layout.name, door.id, layout.region_name(a), layout.region_name(b), layout.region_name(door.a), layout.region_name(door.b));
      ++openings;
    }
  }
  size_t checked = 0;
  const auto probe = [&](const target expectation, const Vec3 point, const std::optional<repair_access>& access) {
    if (!access) return;
    for (const auto height : {1.59f, .84f}) {
      const auto eye = access->feet + Vec3(0, height, 0);
      const auto to_target = point - eye;
      if (to_target.IsNearZero()) continue;
      const auto hit = simulation.aim(eye, to_target.Normalized());
      if (hit && hit->kind == expectation.kind && hit->index == expectation.index) {
        ++checked;
        return;
      }
    }
    utils::error{}("PHY05 '{}': repair '{}' is out of reach from its access point on deck '{}'",
      layout.name, layout.name_of(expectation), layout.decks[access->deck].name);
  };
  for (size_t i = 0; i < layout.patches.size(); ++i) {
    const auto& hull = layout.patches[i];
    if (const auto& aperture = hull.aperture) {
      const auto centre = aperture->inset.centre;
      const Vec3 offset(aperture->inward_x * .18f, 0, 0);
      const auto interior = layout.locate(centre + offset);
      const auto exterior = layout.locate(centre - offset);
      if (interior != hull.owner || exterior != region::outside)
        utils::error{}("PHY05 '{}': damaged opening '{}' touches '{}' and '{}', expected '{}' and outside",
          layout.name, hull.id, layout.region_name(interior), layout.region_name(exterior), layout.region_name(hull.owner));
      ++openings;
    }
    probe({target_kind::hull, uint8_t(i)}, hull.panel.centre, hull.access);
  }
  for (size_t i = 0; i < layout.devices.size(); ++i) {
    const auto& item = layout.devices[i];
    if (item) probe({target_kind::device, uint8_t(i)}, simulation.device_marker(device(i)).centre, item->access);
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
      utils::error{}("PHY05 '{}': hull cell {} of '{}' at ({:.3f}, {:.3f}, {:.3f}) touches '{}' and '{}', expected '{}' and '{}'",
        layout.name, i, strip.name, centre.GetX(), centre.GetY(), centre.GetZ(), layout.region_name(interior),
        layout.region_name(exterior), layout.region_name(strip.inner), layout.region_name(strip.outer));
  }
  std::cout << "PHY05: standing spawn, " << openings << " imported opening endpoints, " << grid.size()
            << " hull cell sides and " << checked << " declared repair sightlines verified\n";
  if (grid.size() == 0) return;
  // Цена правки: разрез одной ячейки (с поиском отпавшего куска) и шов обратно, по 64 ячейкам вразброс.
  const auto stats = simulation.plating_collision();
  const size_t samples = std::min<size_t>(64, grid.size());
  const auto started = std::chrono::steady_clock::now();
  size_t done = 0;
  for (size_t k = 0; k < samples; ++k) {
    const auto cell = target{target_kind::tile, uint32_t(k * grid.size() / samples)};
    if (simulation.state(tile(cell.index)) != plating::intact) continue;
    if (!simulation.operated(cell, action::cut) || !simulation.operated(cell, action::repair))
      utils::error{}("PHY05 '{}': could not cut and weld back hull cell {}", layout.name, cell.index);
    ++done;
  }
  const double each = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count() / double(std::max<size_t>(1, done));
  std::cout << std::format("Plating collision | {} bodies, {} triangles, {:.1f} KB | cut + weld {:.2f} ms per cell over {} cells\n",
                           stats.bodies, stats.triangles, double(stats.bytes) / 1024, each, done);
}

}
