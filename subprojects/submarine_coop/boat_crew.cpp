#include "boat_crew.h"

#include <Jolt/Jolt.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/PhysicsSystem.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <numbers>

#include "devils_engine/kinesis/jolt/convert.h"
#include "devils_engine/utils/error.h"

namespace submarine_coop::boat {
namespace {

namespace kinesis = devils_engine::kinesis;
namespace doll_recipe = kinesis::prototype_doll;
using devils_engine::utils::error;
using kinesis::jolt::to_glm;
using kinesis::jolt::to_jolt;
using JPH::RVec3;

constexpr float pi = std::numbers::pi_v<float>;
// Шаг: идущий сам зашагивает на кромку до 0,45 м (высокая ступень, край настила над трюмом), присевший — до 0,25 м.
// Прыжок: 3,7 м/с вверх — около 0,7 м, на ящик или высокий уступ.
constexpr float step_up = .45f;
constexpr float low_step_up = .25f;
constexpr float jump_speed = 3.7f;
constexpr float standing_height = 1.76f;
constexpr float crouch_height = .99f;
// Камера догоняет глаз после смены тела (лёг в воду, встал, присел) за эту постоянную времени.
constexpr float eye_settle = .12f;
constexpr float walking_speed = 3.0f;
constexpr float crouched_speed = 1.55f;
constexpr float ladder_speed = 1.65f;
constexpr float swimming_speed = 1.5f;
// Пловец лежит: капсула вдоль хода. Плечи шире, но в отверстие человек входит, разворачиваясь боком, поэтому радиус —
// толщина корпуса тела. В воде тело собрано (ноги поджаты), поэтому капсула короче роста.
constexpr float swim_radius = .22f;
constexpr float swim_length = 1.1f;
// Центр пловца над точкой ног присевшего: туда переносится тело при входе в воду.
constexpr float swim_lift = .495f;
constexpr float swim_turn = 3.0f;
// Струя толкает человека не быстрее этого: больше плавания, но без телепортации.
constexpr float crew_jet_limit = 6.0f;
constexpr float submerged_drag = 1.5f;
// Кукла встаёт не раньше, чем через столько шагов после последнего толчка (резкой смены скорости таза или груди, напора
// сильнее порога сбивания), и только простояв спокойно `settle_ticks` подряд: скорость таза и груди меньше
// `rest_linear` и `rest_angular`. Пороги — из PHY03.
constexpr uint64_t impact_ticks = 24;
constexpr int settle_ticks = 8;
constexpr float rest_linear = .5f;
constexpr float rest_angular = 1.35f;
constexpr float impact_linear = .85f;
constexpr float impact_angular = 3.2f;
// Подъём: из почти вертикального корпуса быстро, из лежачего дольше; столько же догоняет глаз.
constexpr int rise_quick = 12;
constexpr int rise_ticks = 36;
// Где встать: точки на кольцах вокруг таза; таз на суше — не выше этого над полом, в воде — любой.
constexpr std::array rise_rings{0.0f, .14f, .28f, .42f, .56f, .70f};
constexpr float rise_lying = 1.0f;
// Неудачный поиск места повторяется не каждый шаг: застрявшая кукла не должна стоить сотен запросов.
constexpr uint64_t rise_retry_ticks = 6;
// Падая, верх тела клонится вперёд с такой скоростью на высоте головы: кукла без мышц иначе может остаться стоять.
constexpr float fall_tip = .8f;
// Плотность звеньев относительно воды: грудь с воздухом в лёгких легче, конечности тяжелее. 71,5 л на 70 кг: на воде
// тело едва держится, грудью вверх.
constexpr std::array<float, limb_count> densities{1.0f, .85f, 1.05f, 1.05f, 1.05f, 1.05f, 1.05f, 1.05f, 1.05f, 1.05f, 1.05f};

float smoothstep(const float value) { return value * value * (3 - 2 * value); }

kinesis::shape_ref capsule(const float height) {
  const float half_height = height / 2;
  return kinesis::capsule_at_feet(crew_radius, half_height - crew_radius, half_height);
}

JPH::RefConst<JPH::Shape> swimmer() {
  return new JPH::RotatedTranslatedShape(Vec3::sZero(), Quat::sRotation(Vec3::sAxisX(), pi / 2),
                                         new JPH::CapsuleShape(swim_length / 2 - swim_radius, swim_radius));
}

limb_state as_state(const Vec3 position, const Quat rotation) { return {to_glm(rotation), to_glm(position)}; }

}

// Всё, что один шаг знает о члене экипажа: его тела, стойка и мир вокруг.
struct crew_walker::member {
  const crew_walker& walker;
  kinesis::character& actor;
  JPH::Ragdoll& doll;
  crew_stance& stance;
  const context& c;
  const boat_layout& layout = c.hull.layout();
  JPH::PhysicsSystem& physics = c.space.system();

  bool fallen() const { return stance.mode == crew_mode::fallen; }

  limb_state limb_at(const limb which) const {
    Vec3 position;
    Quat rotation;
    physics.GetBodyInterface().GetPositionAndRotation(doll.GetBodyID(int(which)), position, rotation);
    return as_state(position, rotation);
  }
  Vec3 limb_position(const limb which) const { return to_jolt(limb_at(which).position); }

  std::array<limb_state, limb_count> pose_now() const {
    std::array<limb_state, limb_count> pose;
    for (size_t i = 0; i < limb_count; ++i) pose[i] = limb_at(limb(i));
    return pose;
  }

  Vec3 raw_eye() const { return walker_eye(actor, doll, stance, physics); }

  static Vec3 walker_eye(const kinesis::character& actor, const JPH::Ragdoll& doll, const crew_stance& stance,
                         const JPH::PhysicsSystem& physics) {
    if (stance.mode == crew_mode::fallen) {
      // Глаз лежащего — в голове куклы, чуть впереди её середины.
      Vec3 position;
      Quat rotation;
      physics.GetBodyInterface().GetPositionAndRotation(doll.GetBodyID(int(limb::head)), position, rotation);
      return position + rotation * Vec3(.08f, .03f, 0);
    }
    const auto at = Vec3(actor->GetPosition());
    if (stance.swim) return at + actor->GetRotation() * Vec3(0, .06f, stance.head * (swim_length / 2 - .14f));
    return at + Vec3(0, stance.low ? crouching_eye : standing_eye, 0);
  }

  const ladder_zone* ladder_under() const {
    return c.hull.ladder_at(Vec3(actor->GetPosition()) - Vec3(0, stance.swim ? swim_lift : 0, 0));
  }

  // Пол под человеком; без попадания — пол отсека.
  float ground_below() const {
    const auto at = fallen() ? limb_position(limb::pelvis) + Vec3(0, .1f, 0) :
                               Vec3(actor->GetPosition()) + Vec3(0, stance.swim ? 0.0f : .3f, 0);
    if (const auto ground = c.hull.floor_under(at)) return *ground;
    const auto where = layout.locate(at);
    return size_t(where) < layout.compartments.size() ? layout.compartments[size_t(where)].floor : at.GetY();
  }

  Vec3 facing() const { return to_jolt(stance.facing); }

  // Поза куклы по телу человека: стоячая, присевшего (наклон вперёд, чтобы не упереться в низкий потолок) или пловца
  // (вдоль капсулы, головой вперёд). Лицо куклы — по +X, повёрнутое на yaw вокруг вертикали.
  std::array<limb_state, limb_count> body_pose() const { return walker.body_pose(actor, stance); }

  bool fits(const JPH::Shape* shape, const Vec3 position, const Quat rotation) const { return c.hull.fits(shape, position, rotation); }

  void fall() {
    const auto seen = raw_eye();
    const auto pose = body_pose();
    const auto root = to_jolt(pose[0].position);
    std::array<JPH::Mat44, limb_count> matrices;
    for (size_t i = 0; i < limb_count; ++i)
      matrices[i] = JPH::Mat44::sRotationTranslation(to_jolt(pose[i].rotation), to_jolt(pose[i].position) - root);
    doll.SetPose(RVec3(root), matrices.data());
    doll.ResetWarmStart();
    const auto velocity = actor->GetLinearVelocity();
    const float base = float(actor->GetPosition().GetY());
    auto& bodies = physics.GetBodyInterface();
    for (size_t i = 0; i < limb_count; ++i) {
      const float tip = fall_tip * std::clamp((pose[i].position.y - base) / 1.6f, 0.0f, 1.0f);
      bodies.SetLinearAndAngularVelocity(doll.GetBodyID(int(i)), velocity + facing() * tip, Vec3::sZero());
    }
    doll.AddToPhysicsSystem(JPH::EActivation::Activate);
    stance.mode = crew_mode::fallen;
    stance.swim = stance.low = false;
    stance.last_impact = c.tick;
    stance.quiet = 0;
    stance.core_motion = {to_glm(velocity), glm::vec3(0), to_glm(velocity), glm::vec3(0)};
    stance.eye_offset += to_glm(seen - raw_eye());
    stance.eye_tau = eye_settle;
  }

  // Вода на кукле, по звену: струя толкает долей потока, которую звено перекрывает (первичный напор целиком,
  // установившийся — долей `settle`), устье затягивает, вода держит по плотности звена и тормозит. Возвращает силу
  // первичного напора на всём теле.
  float doll_water(const float settle) {
    auto& bodies = physics.GetBodyInterface();
    const auto& shapes = doll_recipe::shapes();
    Vec3 total = Vec3::sZero();
    float surge = 0;
    for (size_t i = 0; i < limb_count; ++i) {
      const auto id = doll.GetBodyID(int(i));
      const auto& shape = shapes[i];
      const auto pose = limb_at(limb(i));
      const auto rotation = to_jolt(pose.rotation);
      const auto centre = to_jolt(pose.position);
      const auto along = rotation * Vec3::sAxisY();
      const float half = shape.kind == doll_recipe::form::sphere ? 0.0f : shape.size.y;
      const float radius = shape.kind == doll_recipe::form::box ? std::max(shape.size.x, shape.size.z) : shape.size.x;
      const auto a = centre - along * half, b = centre + along * half;
      Vec3 linear, angular;
      bodies.GetLinearAndAngularVelocity(id, linear, angular);
      auto change = Vec3::sZero();
      const float reach = std::abs(along.GetY()) * half + radius;
      const float surface = c.water.surface_at(centre);
      const float wet = std::clamp((surface - (centre.GetY() - reach)) / (2 * reach), 0.0f, 1.0f);
      for (const auto& stream : c.water.jets()) {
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
      if (wet > 0) {
        change += Vec3(0, gravity_acceleration * wet / densities[i] * tick_seconds, 0);
        change -= linear * std::min(1.0f, submerged_drag * wet * tick_seconds);
        angular -= angular * std::min(1.0f, 2 * submerged_drag * wet * tick_seconds);
      }
      bodies.SetLinearAndAngularVelocity(id, linear + change, angular);
    }
    stance.force = total.Length();
    return surge;
  }

  // Покой куклы по тазу и груди: резкая смена скорости — толчок, малая скорость — спокойный шаг.
  void track_rest(const float surge) {
    if (surge > layout.knockdown) stance.last_impact = c.tick;
    bool calm = true;
    for (size_t i = 0; i < 2; ++i) {
      Vec3 linear, angular;
      physics.GetBodyInterface().GetLinearAndAngularVelocity(doll.GetBodyID(int(i)), linear, angular);
      const auto old_linear = to_jolt(stance.core_motion[2 * i]), old_angular = to_jolt(stance.core_motion[2 * i + 1]);
      stance.core_motion[2 * i] = to_glm(linear);
      stance.core_motion[2 * i + 1] = to_glm(angular);
      if ((linear - old_linear).LengthSq() > impact_linear * impact_linear ||
          (angular - old_angular).LengthSq() > impact_angular * impact_angular)
        stance.last_impact = c.tick;
      calm &= linear.LengthSq() <= rest_linear * rest_linear && angular.LengthSq() <= rest_angular * rest_angular;
    }
    stance.quiet = calm ? std::min(stance.quiet + 1, settle_ticks) : 0;
  }

  void take(const JPH::Shape* shape, const Vec3 position, const Quat rotation, const int length) {
    const auto seen = raw_eye();
    stance.rise_from = pose_now();
    doll.RemoveFromPhysicsSystem();
    stance.mode = crew_mode::rising;
    stance.rise_age = 0;
    stance.rise_length = length;
    stance.stalled = stance.upright_hold = 0;
    stance.head = 1;
    stance.quiet = 0;
    actor->SetPosition(RVec3(position));
    actor->SetRotation(rotation);
    actor.set_shape(c.stepping, shape, FLT_MAX);
    actor->SetLinearVelocity(Vec3::sZero());
    actor.refresh(c.stepping);
    stance.swim = shape == walker.swimming_.GetPtr();
    stance.low = shape == walker.crouching_.get();
    stance.eye_offset += to_glm(seen - raw_eye());
    stance.eye_tau = float(length) * tick_seconds / 2.5f;
  }

  // Встать: успокоившись, кукла ищет рядом с тазом пол, над которым вода не выше шеи, и место для стоящего, а если низко —
  // присевшего. Путь от таза к месту не должен проходить сквозь стену. Лёжа на суше, таз должен быть у пола; в воде нет:
  // держится на плаву и встаёт на дно. Над глубиной кукла всплывает пловцом.
  void recover(const bool disabled) {
    if (disabled || c.tick - stance.last_impact < impact_ticks || stance.quiet < settle_ticks || c.tick < stance.next_try) return;
    stance.next_try = c.tick + rise_retry_ticks;
    const auto pelvis = limb_position(limb::pelvis);
    const auto& handling = layout.handling;
    const float surface = c.water.surface_at(pelvis);
    const bool afloat = pelvis.GetY() < surface;
    const JPH::SpecifiedObjectLayerFilter solid(fixture_layer);
    // Точки вокруг таза в том же отсеке, до которых от него не мешает стена: встать по ту сторону пробоины или проёма
    // нельзя.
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
    const auto below = c.hull.floor_under(pelvis + Vec3(0, .1f, 0));
    const auto* swimming = walker.swimming_.GetPtr();
    const auto* crouching = walker.crouching_.get();
    const auto* standing = walker.standing_.get();
    if (afloat && (!below || surface - *below > handling.neck_m)) {
      // Над глубиной — пловцом: лёжа вдоль тела куклы или горизонтально по четырём сторонам, опуская место по 0,1 м
      // (всплывшую куклу прижимает к потолку). Где тесно — вертикально, как присевший на плаву.
      const auto chest_at = limb_position(limb::chest);
      const auto way = limb_position(limb::head) - pelvis;
      const auto flat = (way * Vec3(1, 0, 1)).NormalizedOr(facing());
      const std::array headings{way.NormalizedOr(facing()), flat, Vec3(-flat.GetZ(), 0, flat.GetX()), -flat,
                                Vec3(flat.GetZ(), 0, -flat.GetX())};
      for (int drop = 0; drop <= 3; ++drop) {
        for (const auto heading : headings) {
          const auto centre = (pelvis + chest_at) * .5f - Vec3(0, .1f * float(drop), 0);
          const auto lying = Quat::sFromTo(Vec3::sAxisZ(), heading);
          if (!fits(swimming, centre, lying)) continue;
          take(swimming, centre, lying, rise_quick);
          return;
        }
      }
      around([&](const Vec3 spot) {
        const auto ground = c.hull.floor_under(spot + Vec3(0, .1f, 0));
        const auto feet = Vec3(spot.GetX(), std::max(pelvis.GetY() - .5f, ground ? *ground + .02f : -1e9f), spot.GetZ());
        if (!fits(crouching, feet, Quat::sIdentity())) return false;
        take(crouching, feet, Quat::sIdentity(), rise_quick);
        return true;
      });
      return;
    }
    // На ноги: пол, над которым вода не выше шеи, и место для стоящего, а если низко — присевшего.
    around([&](const Vec3 spot) {
      const auto ground = c.hull.floor_under(spot + Vec3(0, .1f, 0));
      if (!ground || (!afloat && pelvis.GetY() - *ground > rise_lying)) return false;
      const float water = c.water.surface_at(spot + Vec3(0, .05f, 0));
      if (water - *ground > handling.neck_m) return false;
      const auto feet = Vec3(spot.GetX(), *ground + .02f, spot.GetZ());
      for (const bool crouch : {false, true}) {
        const auto* shape = crouch ? crouching : standing;
        if (!fits(shape, feet, Quat::sIdentity())) continue;
        const float upright = to_jolt(limb_at(limb::chest).rotation).RotateAxisY().GetY();
        take(shape, feet, Quat::sIdentity(), upright > .88f ? rise_quick : rise_ticks);
        return true;
      }
      return false;
    });
  }

  // Струи на человеке: сила — доля потока импульса, которую перекрывает тело; толчок — к скорости воды в сечении. Пока
  // сила меньше порога, ноги держат и толкает только её доля. Первичный напор даёт силу (сбивает) и толчок `push`;
  // установившийся поток не сбивает, а сносит на `drift` с долей `settle` по состоянию человека; `pull` — затягивание к
  // устью снаружи.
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
    float radius = crew_radius;
    if (stance.swim) {
      const auto axis = actor->GetRotation() * Vec3::sAxisZ();
      a = base - axis * (swim_length / 2 - swim_radius);
      b = base + axis * (swim_length / 2 - swim_radius);
      radius = swim_radius;
    } else {
      a = base + Vec3(0, crew_radius, 0);
      b = base + Vec3(0, (stance.low ? crouch_height : standing_height) - crew_radius, 0);
    }
    crew_load result;
    for (const auto& stream : c.water.jets()) {
      if (stream.spray) continue;
      const bool surging = stream.age < layout.handling.surge_s;
      if (const auto touch = contact(stream, a, b, radius)) {
        const auto carry = stream.axis * std::min(mean_speed(stream, touch->along), crew_jet_limit);
        if (!surging) {
          result.drift += carry * settle;
          continue;
        }
        // Струя уже тела останавливается им целиком; в широком потоке тело отклоняет воду, и сила — сопротивление
        // ½·Cd·ρ·A·u², около 0,55 перехваченного потока импульса.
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

  // Тело сменилось мгновенно, взгляд — нет: смещение глаза гаснет за несколько кадров.
  bool change_body(const JPH::Shape* shape, const Vec3 shift, const Quat rotation) {
    const auto position = actor->GetPosition();
    const auto turn = actor->GetRotation();
    const auto seen = raw_eye();
    actor->SetPosition(position + RVec3(shift));
    actor->SetRotation(rotation);
    const bool was_swimming = stance.swim;
    stance.swim = shape == walker.swimming_.GetPtr();
    if (actor.set_shape(c.stepping, shape, .041f)) {
      stance.eye_offset += to_glm(seen - raw_eye());
      return true;
    }
    stance.swim = was_swimming;
    actor->SetPosition(position);
    actor->SetRotation(turn);
    return false;
  }

  void step(const walk_input& input, const std::span<const kinesis::body_handle> pushed, const bool disabled) {
    const auto gravity = physics.GetGravity();
    const auto& handling = layout.handling;
    const auto feet_now = walker_feet(actor, doll, stance, physics);
    const auto place = layout.locate(feet_now);
    const bool in_room = size_t(place) < layout.compartments.size();
    const float surface = c.water.surface_at(feet_now);
    // Глубина — над полом под человеком, а не над ногами: у лежащего пловца «ноги» ниже пола.
    const float ground = ground_below();
    const float depth = std::max(0.0f, surface - ground);
    const bool ladder = stance.mode != crew_mode::fallen && ladder_under() != nullptr;
    // Плывут, когда вода выше шеи; ниже идут по дну, тем медленнее и устойчивее, чем глубже.
    stance.wet = depth > (stance.wet ? handling.neck_m - .15f : handling.neck_m);
    const float immersion = std::clamp(depth / handling.neck_m, 0.0f, 1.0f);
    // Установившийся поток сносит долей по состоянию: сухо, по шею, вплавь; почти полный отсек — уже часть моря и не
    // сносит.
    float settle = stance.swim ? handling.swimming_f : std::lerp(handling.dry_f, handling.neck_f, immersion);
    if (in_room && c.water.fullness(place) >= handling.open_sea_p / 100) settle = 0;
    stance.eye_offset *= std::exp(-tick_seconds / stance.eye_tau);
    if (fallen()) {
      lie(settle);
      return;
    }
    // Первичный напор сильнее порога сбивает с ног: человек падает куклой. Выведенный из строя давлением падает так же и
    // уже не встаёт; упасть можно и самому.
    const auto loads = load(settle);
    stance.force = loads.force.Length();
    if (stance.force > layout.knockdown || disabled || (input.fall && !ladder)) {
      fall();
      lie(settle);
      return;
    }
    // Встающий шаг набирает постепенно, как в PHY03.
    float rising = 1;
    if (stance.mode == crew_mode::rising) {
      rising = float(stance.rise_age) / float(stance.rise_length);
      if (++stance.rise_age >= stance.rise_length) {
        stance.mode = crew_mode::upright;
        stance.eye_tau = eye_settle;
      }
    }
    const Vec3 direction = input.direction.LengthSq() > 1 ? input.direction.Normalized() : input.direction;
    if (const auto flat = direction * Vec3(1, 0, 1); flat.LengthSq() > .01f) stance.facing = to_glm(flat.Normalized());

    // В воде человек ложится, когда плывёт и тело помещается вдоль хода; упёршись лёжа или в тесноте (камера шлюза уже
    // роста), держится вертикально, как присевший.
    const bool moving = direction.LengthSq() > .01f;
    if (stance.upright_hold > 0) --stance.upright_hold;
    const auto* swimming = walker.swimming_.GetPtr();
    if (stance.wet && !stance.swim && !ladder && moving && stance.upright_hold == 0) {
      // Ложится у поверхности: центр тела на 0,2 м под водой, если над водой есть воздух; в залитом доверху отсеке — там
      // же, где был.
      const auto lying = Quat::sFromTo(Vec3::sAxisZ(), direction.Normalized());
      const bool air = in_room && surface < layout.compartments[size_t(place)].top - .3f;
      const float near_surface =
        air ? std::max(swim_lift, depth - .2f - (float(actor->GetPosition().GetY()) - ground)) : swim_lift;
      if (change_body(swimming, Vec3(0, near_surface, 0), lying) || change_body(swimming, Vec3(0, swim_lift, 0), lying)) {
        stance.head = 1;
        stance.stalled = 0;
      }
    } else if (stance.swim && (!stance.wet || stance.stalled > 15) &&
               change_body(walker.crouching_.get(), Vec3(0, ground + .01f - float(actor->GetPosition().GetY()), 0),
                           Quat::sIdentity())) {
      if (stance.wet) stance.upright_hold = 45;
      stance.low = true;
    }
    if (stance.swim && moving) {
      const auto current = actor->GetRotation();
      const auto axis = current * Vec3::sAxisZ();
      if (axis.Dot(direction) * stance.head < 0) stance.head = -stance.head;
      const auto goal = Quat::sFromTo(Vec3::sAxisZ(), direction.Normalized() * stance.head);
      const float cosine = std::min(1.0f, std::abs(current.Dot(goal)));
      const float angle = 2 * std::acos(cosine);
      if (angle > 1e-3f) {
        const auto next = current.SLERP(goal, std::min(1.0f, swim_turn * tick_seconds / angle)).Normalized();
        if (fits(swimming, Vec3(actor->GetPosition()), next)) actor->SetRotation(next);
      }
    } else if (!stance.swim && input.crouch != stance.low) {
      const auto seen = raw_eye();
      if (actor.set_shape(c.stepping, (input.crouch ? walker.crouching_ : walker.standing_).get(), .041f)) {
        stance.low = input.crouch;
        stance.eye_offset += to_glm(seen - raw_eye());
      }
    }
    const float walking = stance.low ? crouched_speed : walking_speed;
    const float speed = rising * (stance.wet ? swimming_speed : std::lerp(walking, std::min(walking, handling.neck_mps), immersion));
    // Идущий идёт по горизонтали; по лестнице и вплавь — куда направлено.
    auto velocity = (stance.wet || ladder ? direction : direction * Vec3(1, 0, 1)) * speed;
    if (ladder) velocity = direction * ladder_speed;
    // Флаг `ladder` взят до смены позы: пловец мог присесть и выйти из коробки лестницы.
    if (const auto* zone = ladder ? ladder_under() : nullptr; zone && walker_feet(actor, doll, stance, physics).GetY() >= zone->stop)
      velocity.SetY(std::min(0.0f, velocity.GetY()));
    // Своя вертикальная скорость — прыжок и падение — хранится отдельно от того, что добавляет вода: иначе снос копится
    // от шага к шагу и держит человека у потолка.
    const bool on_ground = actor.grounded();
    if (stance.wet || ladder) {
      stance.climb = 0;
    } else {
      stance.climb = on_ground ? 0.0f : stance.climb + gravity.GetY() * tick_seconds;
      // Прыжок с опоры: выбраться на кромку настила или ступеньку; в воде по шею — вдвое ниже.
      if (input.jump && on_ground && stance.mode == crew_mode::upright)
        stance.climb = jump_speed * std::lerp(1.0f, .5f, immersion);
      velocity.SetY(stance.climb);
    }
    const float hold = std::min(1.0f, stance.force / layout.knockdown);
    auto stream = loads.push * hold + loads.drift + loads.pull;
    // Стоящего и идущего поток толкает только вбок: поднять его может лишь напор, который сбивает с ног, и тогда он кукла.
    // Вверх и вниз вода несёт только плывущего.
    if (!stance.wet) stream = stream * Vec3(1, 0, 1);
    auto total = velocity + stream + input.carried;
    // Несбитый цепляется руками за проём и стены и продвигается по своему ходу хотя бы на `grip`. Идущему вверх и вниз
    // руки не помогают: иначе с зажатым подъёмом он взлетал бы в воздух.
    const auto course = stance.wet || ladder ? direction : direction * Vec3(1, 0, 1);
    if (course.LengthSq() > .01f && handling.grip_mps > 0) {
      const auto way = course.Normalized();
      const float need = std::min(handling.grip_mps, speed) * std::min(1.0f, course.Length());
      const float along = total.Dot(way);
      if (along < need) total += way * (need - along);
    }
    actor->SetLinearVelocity(total);
    // На подвижное тело (ящик) не зашагивают — его толкают, а забраться можно прыжком: шаг выключен, пока тело в
    // пределах шага от капсулы.
    const auto& bodies = physics.GetBodyInterface();
    const auto feet = Vec3(actor->GetPosition());
    const bool pushing = std::ranges::any_of(pushed, [&](const kinesis::body_handle handle) {
      const auto body = to_jolt(c.registry.id(handle));
      if (body.IsInvalid()) return false;
      JPH::AABox reach = bodies.GetTransformedShape(body).GetWorldSpaceBounds();
      reach.ExpandBy(Vec3::sReplicate(crew_radius + .15f));
      return reach.Contains(feet + Vec3(0, .1f, 0)) || reach.Contains(feet + Vec3(0, step_up, 0));
    });
    const bool walking_floor = !stance.wet && !ladder && !stance.swim && !pushing && stance.mode == crew_mode::upright;
    const float rise = walking_floor ? (stance.low ? low_step_up : step_up) : 0;
    const float stick = stance.wet || ladder ? 0 : .18f;
    const auto before = Vec3(actor->GetPosition());
    actor.update(c.stepping, tick_seconds, to_glm(stance.wet || ladder ? Vec3::sZero() : gravity), rise, stick);
    // Упёрся головой — подъём кончился.
    if (stance.climb > 0) stance.climb = std::min(stance.climb, std::max(0.0f, actor->GetLinearVelocity().GetY()));
    if (stance.swim && moving) {
      const float moved = (Vec3(actor->GetPosition()) - before).Length();
      stance.stalled = moved < .2f * speed * direction.Length() * tick_seconds ? stance.stalled + 1 : 0;
    } else {
      stance.stalled = 0;
    }
  }

  // Лежащая кукла до шага физики: вода на звеньях. Покой и подъём — после шага (settle).
  void lie(const float settle) { stance.last_surge = doll_water(settle); }

  static Vec3 walker_feet(const kinesis::character& actor, const JPH::Ragdoll& doll, const crew_stance& stance,
                          const JPH::PhysicsSystem& physics) {
    // У куклы «ноги» — под тазом: по ним находят отсек и палубу.
    if (stance.mode == crew_mode::fallen) {
      Vec3 position;
      Quat rotation;
      physics.GetBodyInterface().GetPositionAndRotation(doll.GetBodyID(int(limb::pelvis)), position, rotation);
      return position - Vec3(0, .1f, 0);
    }
    return Vec3(actor->GetPosition()) - Vec3(0, stance.swim ? swim_lift : 0, 0);
  }
};

crew_walker::crew_walker()
  : standing_(capsule(standing_height)), crouching_(capsule(crouch_height)), swimming_(swimmer()),
    recipe_(doll_recipe::recipe(doll_layer).get()) {}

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

JPH::Ref<JPH::Ragdoll> crew_walker::make_doll(JPH::PhysicsSystem& physics) const {
  JPH::Ref<JPH::Ragdoll> doll = recipe_->CreateRagdoll(1, 0, &physics);
  if (doll == nullptr || doll->GetBodyCount() != limb_count)
    error{}("submarine_coop crew: no body slots for the {} limbs of the crew member's doll", limb_count);
  return doll;
}

void crew_walker::step(kinesis::character& actor, JPH::Ragdoll& doll, crew_stance& stance, const walk_input& input,
                       const std::span<const kinesis::body_handle> pushed, const bool disabled, const context& c) const {
  member{*this, actor, doll, stance, c}.step(input, pushed, disabled);
}

void crew_walker::settle(kinesis::character& actor, JPH::Ragdoll& doll, crew_stance& stance, const bool disabled,
                         const context& c) const {
  if (stance.mode != crew_mode::fallen) return;
  member body{*this, actor, doll, stance, c};
  body.track_rest(stance.last_surge);
  body.recover(disabled);
}

void crew_walker::board(kinesis::character& actor, crew_stance& stance, const context& c) const {
  const auto feet = Vec3(actor->GetPosition());
  if (c.hull.fits(standing_.get(), feet, Quat::sIdentity()) || !c.hull.fits(crouching_.get(), feet, Quat::sIdentity())) return;
  if (actor.set_shape(c.stepping, crouching_.get(), FLT_MAX)) stance.low = true;
}

void crew_walker::leave(JPH::Ragdoll& doll, crew_stance& stance) {
  if (stance.mode == crew_mode::fallen) doll.RemoveFromPhysicsSystem();
  stance = {};
}

Vec3 crew_walker::eye(const JPH::PhysicsSystem& physics, const kinesis::character& actor, const JPH::Ragdoll& doll,
                      const crew_stance& stance) {
  return member::walker_eye(actor, doll, stance, physics) + to_jolt(stance.eye_offset);
}

Vec3 crew_walker::chest(const JPH::PhysicsSystem& physics, const kinesis::character& actor, const JPH::Ragdoll& doll,
                        const crew_stance& stance) {
  if (stance.mode == crew_mode::fallen) {
    Vec3 position;
    Quat rotation;
    physics.GetBodyInterface().GetPositionAndRotation(doll.GetBodyID(int(limb::chest)), position, rotation);
    return position;
  }
  const auto at = Vec3(actor->GetPosition());
  if (stance.swim) return at;
  return at + Vec3(0, stance.low ? .6f : 1.25f, 0);
}

Vec3 crew_walker::feet(const JPH::PhysicsSystem& physics, const kinesis::character& actor, const JPH::Ragdoll& doll,
                       const crew_stance& stance) {
  return member::walker_feet(actor, doll, stance, physics);
}

std::array<limb_state, limb_count> crew_walker::body_pose(const kinesis::character& actor, const crew_stance& stance) const {
  const auto position = Vec3(actor->GetPosition());
  const auto facing = to_jolt(stance.facing);
  // Лицо куклы — по +X позы; поворот yaw вокруг +Y ставит его по направлению взгляда.
  const float yaw = std::atan2(-facing.GetZ(), facing.GetX());
  const auto parts = doll_recipe::standing_pose(glm::vec3(0), yaw);
  Quat turn = Quat::sIdentity();
  Vec3 pivot = Vec3::sZero();
  if (stance.swim) {
    turn = actor->GetRotation() * Quat::sRotation(Vec3::sAxisX(), stance.head * pi / 2) *
           Quat::sRotation(Vec3::sAxisY(), yaw).Conjugated();
    pivot = Vec3(0, .9f, 0);
  } else if (stance.low) {
    turn = Quat::sRotation(Vec3::sAxisY().Cross(facing).NormalizedOr(Vec3::sAxisZ()), 1.05f);
  }
  std::array<limb_state, limb_count> pose;
  for (size_t i = 0; i < limb_count; ++i) {
    pose[i] = as_state(position + turn * (to_jolt(parts[i].position) - pivot), (turn * to_jolt(parts[i].rotation)).Normalized());
  }
  return pose;
}

std::array<limb_state, limb_count> crew_walker::pose(const JPH::PhysicsSystem& physics, const kinesis::character& actor,
                                                     const JPH::Ragdoll& doll, const crew_stance& stance) const {
  if (stance.mode == crew_mode::fallen) {
    std::array<limb_state, limb_count> lying;
    const auto& bodies = physics.GetBodyInterface();
    for (size_t i = 0; i < limb_count; ++i) {
      Vec3 position;
      Quat rotation;
      bodies.GetPositionAndRotation(doll.GetBodyID(int(i)), position, rotation);
      lying[i] = as_state(position, rotation);
    }
    return lying;
  }
  auto shown = body_pose(actor, stance);
  if (stance.mode == crew_mode::rising && stance.rise_length > 0) {
    const float blend = smoothstep(float(stance.rise_age) / float(stance.rise_length));
    for (size_t i = 0; i < limb_count; ++i) {
      const auto& from = stance.rise_from[i];
      shown[i] = {glm::normalize(glm::slerp(from.rotation, shown[i].rotation, blend)),
                  from.position + (shown[i].position - from.position) * blend};
    }
  }
  return shown;
}

std::span<const JPH::BodyID> crew_walker::limbs(const JPH::Ragdoll& doll, const crew_stance& stance) {
  if (stance.mode != crew_mode::fallen) return {};
  const auto& ids = doll.GetBodyIDs();
  return {ids.data(), ids.size()};
}

}
