#include "simulation.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <mutex>
#include <tuple>
#include <unordered_map>
#include <utility>

#include <Jolt/Jolt.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/PhysicsSystem.h>

#include "devils_engine/kinesis/character.h"
#include "devils_engine/kinesis/jolt/convert.h"
#include "devils_engine/kinesis/world.h"
#include "devils_engine/utils/error.h"
#include "runtime.h"

namespace submarine_coop {
namespace {

namespace originator = devils_engine::originator;
namespace utils = devils_engine::utils;
using originator::chunk_key;

namespace kinesis = devils_engine::kinesis;

constexpr JPH::ObjectLayer rock_layer = 0;
constexpr JPH::ObjectLayer hull_layer = 1;
constexpr kinesis::layer exterior_layers[] = {{"rock", 0}, {"hull", 1}};
constexpr kinesis::layer_pair exterior_collisions[] = {{rock_layer, hull_layer}};
constexpr float mass_kg = 12000.0f;
constexpr float brake_acceleration = 6.0f;
constexpr float mesh_margin = 0.4f;
constexpr float stop_margin = 0.15f;
// The berth capture continues the hull's own motion and closes on the berth at latch_speed: the last tick of the
// capture is the bump of the latch. Its length follows the distance and the turn to the berth.
constexpr float capture_peak_speed = .8f;
constexpr float capture_peak_turn = .35f;
constexpr float capture_min_seconds = 1.1f;
constexpr float latch_speed = .12f;
constexpr uint32_t berth_fixture_slots = 12;
constexpr float lookahead_seconds = 0.7f;
constexpr int64_t origin_radius_chunks = 4;
static_assert(chunk_span == gn09_next::chunk_cells);

JPH::Vec3 fp(const glm::vec3 v) { return {v.x, v.y, v.z}; }
glm::vec3 vector(const JPH::Vec3Arg v) { return {v.GetX(), v.GetY(), v.GetZ()}; }
glm::quat rotation(const JPH::QuatArg q) { return {q.GetW(), q.GetX(), q.GetY(), q.GetZ()}; }
JPH::Quat rotation(const glm::quat& q) { return {q.x, q.y, q.z, q.w}; }

// Blows of the hull against the rock (решение автора 2026-12-09): pressing into the rock faster than ram_speed at a new
// contact is a ram, sliding along it faster than scrape_speed scrapes once every scrape_spacing metres of the slide.
constexpr float ram_speed = 1.5f;
constexpr float scrape_speed = 1.0f;
constexpr float scrape_spacing = 1.5f;
// A ram stops the hull or throws it back; contacts made again within this time are the same blow.
constexpr uint32_t ram_quiet_ticks = 30;

// A contact of the hull with the rock: the mean of the manifold's points on the hull, the normal from the hull into the
// rock and the velocity of the hull's point, before the solver answers it.
struct rock_contact {
  glm::vec3 point{0};
  glm::vec3 normal{0};
  glm::vec3 velocity{0};
  bool added = false;
};

// Jolt calls it from the threads of the step in any order: the contacts are sorted after the step.
struct contacts : JPH::ContactListener {
  JPH::BodyID hull;
  bool touched = false;
  std::mutex guard;
  std::vector<rock_contact> found;

  void note(const JPH::Body& first, const JPH::Body& second, const JPH::ContactManifold& manifold, const bool added) {
    const bool hull_first = first.GetID() == hull;
    const auto& body = hull_first ? first : second;
    const auto& points = hull_first ? manifold.mRelativeContactPointsOn1 : manifold.mRelativeContactPointsOn2;
    std::lock_guard lock(guard);
    touched = true;
    if (body.GetID() != hull || points.empty()) return;
    JPH::Vec3 sum = JPH::Vec3::sZero();
    for (uint32_t i = 0; i < points.size(); ++i) sum += points[i];
    const auto point = manifold.mBaseOffset + sum / float(points.size());
    // The manifold's normal points from the first body to the second.
    const auto normal = hull_first ? manifold.mWorldSpaceNormal : -manifold.mWorldSpaceNormal;
    found.push_back({vector(JPH::Vec3(point)), vector(normal), vector(body.GetPointVelocity(point)), added});
  }

  void OnContactAdded(const JPH::Body& first, const JPH::Body& second, const JPH::ContactManifold& manifold,
                      JPH::ContactSettings&) override {
    note(first, second, manifold, true);
  }

  void OnContactPersisted(const JPH::Body& first, const JPH::Body& second, const JPH::ContactManifold& manifold,
                          JPH::ContactSettings&) override {
    note(first, second, manifold, false);
  }
};


glm::dvec3 position(const originator::const_field_accessor& field, const size_t i) {
  return {field.get(i, 0), field.get(i, 1), field.get(i, 2)};
}

struct cooked_chunk {
  chunk_key key;
  JPH::RefConst<JPH::Shape> shape;
  double milliseconds = 0.0;
};

cooked_chunk cook(const chunk_key& key, const originator::generator_result& chunk) {
  const auto began = std::chrono::steady_clock::now();
  const auto origin = chunks::absolute_position({key, {}}, chunk_span);
  JPH::TriangleList triangles;
  for (const std::string_view buffer : {"surface", "structure_surface"}) {
    const auto points = chunk.field(buffer, "position");
    if (points.count() % 3 != 0) {
      utils::error{}("submarine_coop chunk ({}, {}, {}) {}: {} vertices do not form triangles",
                     key.x, key.y, key.z, buffer, points.count());
    }
    triangles.reserve(triangles.size() + points.count() / 3);
    for (size_t i = 0; i < points.count(); i += 3) {
      const auto a = fp(glm::vec3(position(points, i) - origin));
      const auto b = fp(glm::vec3(position(points, i + 1) - origin));
      const auto c = fp(glm::vec3(position(points, i + 2) - origin));
      if (buffer == "surface") {
        // GN09 winds the density surface towards positive density (rock). Jolt needs the water face.
        triangles.emplace_back(a, c, b);
      } else {
        // The station generator already winds its wall boxes outwards.
        triangles.emplace_back(a, b, c);
      }
    }
  }

  cooked_chunk result{key, nullptr, 0.0};
  if (!triangles.empty()) {
    const JPH::MeshShapeSettings settings(triangles);
    if (!settings.mIndexedTriangles.empty()) {
      const auto shape = settings.Create();
      if (shape.HasError()) {
        utils::error{}("submarine_coop chunk ({}, {}, {}): Jolt rejected {} triangles ({})",
                       key.x, key.y, key.z, triangles.size(), shape.GetError().c_str());
      }
      result.shape = shape.Get();
    }
  }
  result.milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
  return result;
}

// The hull's rough outer form from the boat set, around the hull's centre in the hull's axes.
JPH::RefConst<JPH::ConvexHullShape> build_hull(const std::span<const glm::vec3> form) {
  JPH::Array<JPH::Vec3> points;
  for (const auto p : form) points.emplace_back(p.x, p.y, p.z);
  const auto result = JPH::ConvexHullShapeSettings(points).Create();
  if (result.HasError()) utils::error{}("submarine_coop hull: the outer form of {} points: {}", form.size(), result.GetError().c_str());
  return static_cast<const JPH::ConvexHullShape*>(result.Get().GetPtr());
}

glm::vec3 half_extent_of(const std::span<const glm::vec3> form) {
  glm::vec3 half(0);
  for (const auto p : form) half = glm::max(half, glm::abs(p));
  return half;
}

glm::vec3 clamp_length(const glm::vec3 value, const float limit) {
  const auto length = glm::length(value);
  return length > limit ? value * (limit / length) : value;
}

}

launch_site starting_site(gn09_next::runtime& world, const uint64_t seed) {
  const auto start = world.start(seed, 0, 0);
  launch_site site{{{}, {start[0], start[1], start[2]}}, 0.0f};
  chunks::rebase(site.position, chunk_span);
  const glm::dvec3 centre{start[0], start[1], start[2]};
  const auto terrain = world.chain().get("terrain", seed, gn09_next::key(0, 0));
  const auto a = terrain->field("passages", "a");
  const auto b = terrain->field("passages", "b");
  double nearest = 2.0;
  for (size_t i = 0; i < a.count(); ++i) {
    const auto first = position(a, i);
    const auto second = position(b, i);
    const bool forward = glm::length(first - centre) < glm::length(second - centre);
    const auto distance = glm::length((forward ? first : second) - centre);
    const auto direction = (second - first) * (forward ? 1.0 : -1.0);
    if (distance < nearest && std::hypot(direction.x, direction.z) > std::abs(direction.y)) {
      nearest = distance;
      site.heading = heading_of(direction);
    }
  }
  return site;
}

struct simulation::implementation {
  gn09_next::runtime& world;
  uint64_t seed;
  chunks::chunk_window window;

  contacts contact;
  kinesis::world space;
  JPH::PhysicsSystem& physics = space.system();
  kinesis::step_context stepping{8 * 1024 * 1024};

  JPH::RefConst<JPH::ConvexHullShape> shape;
  glm::vec3 half_extent{0};
  float hull_radius = 0.0f;
  float yaw_inertia = 0.0f;
  JPH::BodyID hull_id;
  hull_state state;
  physics_stats stats;
  std::vector<std::array<glm::vec3, 3>> triangles;
  std::vector<cooked_chunk> delivered;
  std::vector<chunk_key> published;
  std::vector<hull_impact> impacts;
  uint32_t ram_quiet = 0;
  float slid = 0;
  std::optional<std::vector<chunk_key>> scripted;
  std::unordered_map<chunk_key, JPH::BodyID, chunks::chunk_key_hash> resident;
  bool berthed = false;
  struct capture {
    hull_state from;
    launch_site target;
    uint32_t ticks = 0;
    uint32_t tick = 0;
  };
  std::optional<capture> docking;
  std::vector<JPH::BodyID> berth_fixtures;
  kinesis::character pedestrian;
  std::optional<outpost_walker> walker;

  implementation(gn09_next::runtime& world, const uint64_t seed, const launch_site& start,
                 const chunks::chunk_window window, const std::span<const glm::vec3> form)
      : world(world), seed(seed), window(window), space(world_desc(window, start.position.key)), shape(build_hull(form)),
        half_extent(half_extent_of(form)) {
    this->window.centre = space.frame().origin;
    state.position = start.position;
    state.rotation = heading_rotation(start.heading);
    physics.SetContactListener(&contact);
    resident.reserve(window.volume());
    for (uint32_t i = 0; i < shape->GetNumPoints(); ++i) {
      hull_radius = std::max(hull_radius, shape->GetPoint(i).Length());
    }
    for (uint32_t i = 0; i < shape->GetNumFaces(); ++i) {
      std::vector<uint32_t> indices(shape->GetNumVerticesInFace(i));
      shape->GetFaceVertices(i, uint32_t(indices.size()), indices.data());
      const auto a = vector(shape->GetPoint(indices[0]));
      for (size_t j = 1; j + 1 < indices.size(); ++j) {
        triangles.push_back({a, vector(shape->GetPoint(indices[j])), vector(shape->GetPoint(indices[j + 1]))});
      }
    }
  }

  // One body per resident chunk, the hull and the berth fixtures. The world counts from the hull's
  // starting chunk; shift_origin moves that start along with the hull.
  static kinesis::world_desc world_desc(const chunks::chunk_window& window, const chunk_key& origin) {
    const auto body_capacity = uint32_t(window.volume() + 1 + berth_fixture_slots);
    return {"submarine exterior", exterior_layers, 2, exterior_collisions, {body_capacity, 0, body_capacity, 1024},
            kinesis::chunk_frame{origin, chunk_span}};
  }

  ~implementation() {
    for (const auto id : berth_fixtures) remove(id);
    for (const auto& [key, id] : resident) remove(id);
    remove(hull_id);
  }

  JPH::BodyInterface& bodies() { return physics.GetBodyInterface(); }
  void remove(const JPH::BodyID id) {
    if (id.IsInvalid()) return;
    bodies().RemoveBody(id);
    bodies().DestroyBody(id);
  }

  glm::vec3 local(const chunks::local_frame& p) const {
    return space.local(p);
  }

  chunk_key stream_centre() const { return walker ? walker->feet.key : state.position.key; }

  bool ready(const chunks::local_frame& point, const double radius) const {
    auto low = chunks::local_frame{point.key, point.position - glm::dvec3(radius)};
    auto high = chunks::local_frame{point.key, point.position + glm::dvec3(radius)};
    chunks::rebase(low, chunk_span);
    chunks::rebase(high, chunk_span);
    for (int64_t z = low.key.z; z <= high.key.z; ++z)
      for (int64_t y = low.key.y; y <= high.key.y; ++y)
        for (int64_t x = low.key.x; x <= high.key.x; ++x)
          if (!resident.contains(chunk_key{x, y, z})) return false;
    return true;
  }

  std::optional<float> surface_hit(const glm::vec3& from, const glm::vec3& offset) const {
    const JPH::RRayCast ray(fp(from), fp(offset));
    JPH::ClosestHitCollisionCollector<JPH::CastRayCollector> hit;
    JPH::RayCastSettings settings;
    settings.SetBackFaceMode(JPH::EBackFaceMode::CollideWithBackFaces);
    const JPH::IgnoreSingleBodyFilter without_hull(hull_id);
    physics.GetNarrowPhaseQuery().CastRay(ray, settings, hit, {}, {}, without_hull);
    if (hit.HadHit()) return hit.mHit.mFraction;
    return std::nullopt;
  }

  // The collision window moves only together with the streamer's (see simulation::move_window).
  chunk_key move_window() {
    const auto centre = stream_centre();
    if (window.centre == centre) return centre;
    window.centre = centre;
    for (auto it = resident.begin(); it != resident.end();) {
      if (window.contains(it->first)) {
        ++it;
        continue;
      }
      if (!it->second.IsInvalid()) --stats.static_bodies;
      remove(it->second);
      ++stats.unloaded;
      it = resident.erase(it);
    }
    stats.resident = resident.size();
    return centre;
  }

  // Live, a tick publishes every chunk delivered since the last one, in the order of delivery. A replay names the
  // chunks of each tick (script_publication): the tick publishes exactly those, in that order, and the other deliveries
  // wait for the tick that names them; deliveries that left the window are dropped.
  void publish_chunks() {
    published.clear();
    if (!scripted && delivered.empty()) return;
    const auto began = std::chrono::steady_clock::now();
    if (scripted) {
      for (const auto& key : *scripted) {
        const auto found = std::ranges::find(delivered, key, &cooked_chunk::key);
        if (found == delivered.end())
          utils::error{}("submarine_coop tick {}: the replayed chunk ({}, {}, {}) is not delivered", state.tick, key.x, key.y, key.z);
        if (!window.contains(key) || resident.contains(key))
          utils::error{}("submarine_coop tick {}: the replayed chunk ({}, {}, {}) is outside the window or already published",
                         state.tick, key.x, key.y, key.z);
        publish(*found);
        delivered.erase(found);
      }
      scripted.reset();
      std::erase_if(delivered, [this](const cooked_chunk& chunk) {
        return !window.contains(chunk.key) || resident.contains(chunk.key);
      });
    } else {
      for (const auto& chunk : delivered) {
        if (window.contains(chunk.key) && !resident.contains(chunk.key)) publish(chunk);
      }
      delivered.clear();
    }
    stats.resident = resident.size();
    stats.worst_publication_ms = std::max(stats.worst_publication_ms,
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count());
  }

  void publish(const cooked_chunk& chunk) {
    JPH::BodyID id;
    if (chunk.shape != nullptr) {
      const auto p = fp(space.local({chunk.key, {}}));
      JPH::BodyCreationSettings settings(chunk.shape, p, JPH::Quat::sIdentity(), JPH::EMotionType::Static, rock_layer);
      settings.mFriction = 0.4f;
      id = bodies().CreateAndAddBody(settings, JPH::EActivation::DontActivate);
      if (id.IsInvalid()) {
        utils::error{}("submarine_coop chunk ({}, {}, {}): static body exceeds capacity {}",
                       chunk.key.x, chunk.key.y, chunk.key.z, window.volume() + 1);
      }
      ++stats.static_bodies;
    }
    resident.emplace(chunk.key, id);
    published.push_back(chunk.key);
    stats.worst_cooking_ms = std::max(stats.worst_cooking_ms, chunk.milliseconds);
  }

  float gap_to_unready() const {
    // A yaw-independent hull radius and distance in the infinity norm bound motion even
    // when a contact redirects the boat or the pilot turns while braking.
    const float scan = hull_radius + mesh_margin + stop_margin + max_speed * lookahead_seconds
                       + max_speed * max_speed / (2 * brake_acceleration);
    const auto& p = state.position;
    auto low = chunks::local_frame{p.key, p.position - glm::dvec3(scan)};
    auto high = chunks::local_frame{p.key, p.position + glm::dvec3(scan)};
    chunks::rebase(low, chunk_span);
    chunks::rebase(high, chunk_span);
    float nearest = scan;
    for (int64_t z = low.key.z; z <= high.key.z; ++z) {
      for (int64_t y = low.key.y; y <= high.key.y; ++y) {
        for (int64_t x = low.key.x; x <= high.key.x; ++x) {
          const chunk_key key{x, y, z};
          if (resident.contains(key)) continue;
          const glm::vec3 delta = chunks::chunk_offset(key, p.key, chunk_span) - glm::vec3(p.position);
          const auto distance = glm::max(delta, -delta - glm::vec3(chunk_span));
          nearest = std::min(nearest, std::max({distance.x, distance.y, distance.z, 0.0f}));
        }
      }
    }
    return nearest - hull_radius - mesh_margin;
  }

  void check_launch() {
    // A triangle-free chunk can be full of rock. Probe the launch volume against the original field
    // as well as the published shapes (which also include the station walls).
    const auto centre = chunks::absolute_position(state.position, chunk_span);
    std::unordered_map<chunk_key, std::shared_ptr<const originator::primitive_field>, chunks::chunk_key_hash> fields;
    for (int x = -5; x <= 5; ++x) {
      for (int y = -2; y <= 2; ++y) {
        for (int z = -2; z <= 2; ++z) {
          const auto offset = half_extent * glm::vec3(float(x) / 5, float(y) / 2, float(z) / 2);
          const auto p = centre + glm::dvec3(state.rotation * offset);
          chunks::local_frame frame{{}, p};
          chunks::rebase(frame, chunk_span);
          auto& field = fields[frame.key];
          if (!field) {
            field = world.chain().field("landscape", seed, gn09_next::key(frame.key.x, frame.key.y, frame.key.z), "solid");
          }
          if (field->value({p.x, p.y, p.z}).value >= 0.0) {
            utils::error{}("submarine_coop seed {}: launch volume crosses rock at ({:.2f}, {:.2f}, {:.2f})",
                           seed, p.x, p.y, p.z);
          }
        }
      }
    }

    const auto p = fp(local(state.position));
    const auto q = rotation(state.rotation);
    JPH::CollideShapeSettings settings;
    settings.mBackFaceMode = JPH::EBackFaceMode::CollideWithBackFaces;
    JPH::AnyHitCollisionCollector<JPH::CollideShapeCollector> collision;
    physics.GetNarrowPhaseQuery().CollideShape(shape, JPH::Vec3::sOne(), JPH::RMat44::sRotationTranslation(q, p),
                                             settings, p, collision);
    if (collision.HadHit()) {
      utils::error{}("submarine_coop seed {}: hull overlaps published collision at ({:.2f}, {:.2f}, {:.2f})",
                     seed, centre.x, centre.y, centre.z);
    }
  }

  void launch() {
    check_launch();
    JPH::BodyCreationSettings settings(shape, fp(local(state.position)), rotation(state.rotation),
                                      JPH::EMotionType::Dynamic, hull_layer);
    settings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
    settings.mMassPropertiesOverride.mMass = mass_kg;
    settings.mMotionQuality = JPH::EMotionQuality::LinearCast;
    settings.mEnhancedInternalEdgeRemoval = true;
    settings.mAllowedDOFs = JPH::EAllowedDOFs::TranslationX | JPH::EAllowedDOFs::TranslationY |
                            JPH::EAllowedDOFs::TranslationZ | JPH::EAllowedDOFs::RotationY;
    settings.mMaxLinearVelocity = max_speed;
    settings.mMaxAngularVelocity = 0.8f;
    settings.mAllowSleeping = false;
    settings.mLinearDamping = 0.0f;
    settings.mAngularDamping = 0.0f;
    settings.mFriction = 0.24f;
    hull_id = bodies().CreateAndAddBody(settings, JPH::EActivation::Activate);
    contact.hull = hull_id;
    if (hull_id.IsInvalid()) utils::error{}("submarine_coop: unable to allocate hull in {} body slots", window.volume() + 1);
    yaw_inertia = 1.0f / bodies().GetInverseInertia(hull_id)(1, 1);
    stats.launched = true;
  }

  void shift_origin() {
    const auto shift = chunks::chunk_offset(state.position.key, space.frame().origin, chunk_span);
    if (std::max({std::abs(shift.x), std::abs(shift.y), std::abs(shift.z)}) < origin_radius_chunks * chunk_span) return;
    space.shift_origin(state.position.key);
    ++stats.origin_shifts;
  }

  void step(const helm& command) {
    impacts.clear();
    publish_chunks();
    if (berthed) {
      state.linear_velocity = state.angular_velocity = glm::vec3(0);
      ++state.tick;
      return;
    }
    if (docking) {
      advance_berth();
      return;
    }
    const float gap = gap_to_unready();
    if (!stats.launched) {
      if (gap < stop_margin) return;
      launch();
    }
    const auto forward = state.rotation * glm::vec3(1, 0, 0);
    const float available = std::max(0.0f, gap - stop_margin);
    // v*t covers preparation before braking. Solving v*t + v*v/(2*a) <= available
    // gives the speed limit while approaching a missing part of the window.
    constexpr float lead = brake_acceleration * lookahead_seconds;
    stats.clearance_speed = std::clamp(std::sqrt(lead * lead + 2 * brake_acceleration * available) - lead,
                                       0.0f, max_speed);
    if (stats.clearance_speed < 0.10f) stats.clearance_speed = 0.0f;

    const float thrust = command.thrust * (command.thrust >= 0 ? max_speed : 3.0f);
    const auto requested = command.powered ? forward * thrust + glm::vec3(0, command.vertical_thrust * 2.5f, 0) : glm::vec3(0);
    const auto target = clamp_length(requested, stats.clearance_speed);
    const auto velocity = vector(bodies().GetLinearVelocity(hull_id));
    const bool braking = stats.clearance_speed < glm::length(velocity);
    const bool coasting = (!command.powered || command.coast) && !braking;
    const auto acceleration = coasting ? -coasting_drag * velocity :
      clamp_length((target - velocity) * (braking ? 5.0f : 1.8f), braking ? brake_acceleration : 3.0f);
    // The first hull is always submerged. Buoyancy balances gravity; the velocity response
    // supplies water resistance and the bounded thrust of this prototype.
    bodies().AddForce(hull_id, (fp(acceleration) - physics.GetGravity()) * mass_kg);
    // A positive rudder turns to starboard, which is a negative rotation about +Y.
    const float yaw_rate = command.powered ? -command.rudder * 0.65f : 0.0f;
    const float yaw_change = yaw_rate - bodies().GetAngularVelocity(hull_id).GetY();
    bodies().AddTorque(hull_id, JPH::Vec3(0, std::clamp(yaw_change * (coasting ? .85f : 4.0f), -1.8f, 1.8f) * yaw_inertia, 0));

    contact.touched = false;
    contact.found.clear();
    const auto before = bodies().GetCenterOfMassTransform(hull_id).InversedRotationTranslation();
    space.step(stepping, tick_seconds, 1);
    ++state.tick;
    if (contact.touched) ++stats.contact_ticks;
    find_impacts(before);
    const auto pose = bodies().GetCenterOfMassTransform(hull_id);
    state.position = space.address(vector(pose.GetTranslation()));
    state.rotation = rotation(pose.GetQuaternion());
    state.linear_velocity = vector(bodies().GetLinearVelocity(hull_id));
    state.angular_velocity = vector(bodies().GetAngularVelocity(hull_id));
    if (gap_to_unready() < -mesh_margin) {
      utils::error{}("submarine_coop tick {}: hull reached unpublished collision near chunk ({}, {}, {})",
                     state.tick, state.position.key.x, state.position.key.y, state.position.key.z);
    }
    shift_origin();
  }

  // The blows of this tick from the contacts the step found, in the hull's axes before the step (the pose the contacts
  // were found in): the strongest new ram, and a scrape where the fastest slide has gone scrape_spacing metres.
  void find_impacts(const JPH::Mat44& to_hull) {
    auto& found = contact.found;
    std::ranges::sort(found, [](const rock_contact& a, const rock_contact& b) {
      return std::tie(a.point.x, a.point.y, a.point.z, a.normal.x, a.normal.y, a.normal.z) <
             std::tie(b.point.x, b.point.y, b.point.z, b.normal.x, b.normal.y, b.normal.z);
    });
    const auto hull_point = [&](const glm::vec3 p) { return vector(to_hull * fp(p)); };
    const auto hull_direction = [&](const glm::vec3 d) { return vector(to_hull.Multiply3x3(fp(d))); };
    const rock_contact* ram = nullptr;
    const rock_contact* slide = nullptr;
    float ram_into = ram_speed, slide_along = scrape_speed;
    for (const auto& item : found) {
      const float into = glm::dot(item.velocity, item.normal);
      const float along = glm::length(item.velocity - item.normal * into);
      if (item.added && into > ram_into) {
        ram = &item;
        ram_into = into;
      }
      if (along > slide_along) {
        slide = &item;
        slide_along = along;
      }
    }
    if (ram_quiet > 0) --ram_quiet;
    if (ram && ram_quiet == 0) {
      impacts.push_back({impact_kind::ram, hull_point(ram->point), hull_direction(ram->normal), ram_into});
      ram_quiet = ram_quiet_ticks;
    }
    if (!slide) {
      slid = 0;
      return;
    }
    slid += slide_along * tick_seconds;
    if (slid < scrape_spacing) return;
    slid = 0;
    const auto run = slide->velocity - slide->normal * glm::dot(slide->velocity, slide->normal);
    impacts.push_back({impact_kind::scrape, hull_point(slide->point), hull_direction(glm::normalize(run)), slide_along});
  }

  void stop_hull(const JPH::EMotionType type) {
    bodies().SetLinearAndAngularVelocity(hull_id, JPH::Vec3::sZero(), JPH::Vec3::sZero());
    bodies().SetMotionType(hull_id, type, JPH::EActivation::Activate);
    state.linear_velocity = state.angular_velocity = glm::vec3(0);
  }

  float heading_error(const float heading) const {
    return std::remainder(heading - heading_of(state.rotation * glm::vec3(1, 0, 0)), 2 * JPH::JPH_PI);
  }

  bool can_berth(const launch_site& target) const {
    return stats.launched && !berthed && !docking && ready(target.position, hull_radius + .8) &&
           glm::distance(chunks::absolute_position(state.position, chunk_span),
                         chunks::absolute_position(target.position, chunk_span)) <= berth_range &&
           std::abs(heading_error(target.heading)) <= berth_yaw_range && glm::length(state.linear_velocity) <= .50f &&
           glm::length(state.angular_velocity) <= .22f;
  }

  bool capture_clear(const chunks::local_frame& frame, const glm::quat& orientation) const {
    if (!ready(frame, hull_radius + mesh_margin)) return false;
    const auto p = fp(local(frame));
    JPH::CollideShapeSettings settings;
    settings.mBackFaceMode = JPH::EBackFaceMode::CollideWithBackFaces;
    JPH::AnyHitCollisionCollector<JPH::CollideShapeCollector> hit;
    physics.GetNarrowPhaseQuery().CollideShape(shape, JPH::Vec3::sOne(),
        JPH::RMat44::sRotationTranslation(rotation(orientation), p), settings, p, hit, {}, {},
        JPH::IgnoreSingleBodyFilter(hull_id));
    return !hit.HadHit();
  }

  bool begin_berth(const launch_site& target) {
    if (!can_berth(target) || !capture_clear(target.position, heading_rotation(target.heading))) return false;
    const auto distance = glm::distance(chunks::absolute_position(state.position, chunk_span),
                                        chunks::absolute_position(target.position, chunk_span));
    // A cubic from rest-to-rest peaks at 1.5 times its mean rate.
    const float seconds = std::max({capture_min_seconds, 1.5f * float(distance) / capture_peak_speed,
                                    1.5f * std::abs(heading_error(target.heading)) / capture_peak_turn});
    docking = capture{state, target, uint32_t(std::ceil(seconds / tick_seconds))};
    bodies().SetMotionType(hull_id, JPH::EMotionType::Kinematic, JPH::EActivation::Activate);
    return true;
  }

  // Hermite curves from the pose and velocity the capture started with to the berth, reached at latch_speed with no
  // turn left: no jump of velocity at the start, a bump of latch_speed at the end.
  void advance_berth() {
    auto& capture = *docking;
    const double s = double(++capture.tick) / double(capture.ticks);
    const double h10 = s * s * s - 2 * s * s + s, h01 = 3 * s * s - 2 * s * s * s, h11 = s * s * s - s * s;
    const double seconds = double(capture.ticks) * tick_seconds;
    const auto from = chunks::absolute_position(capture.from.position, chunk_span);
    const auto target = chunks::absolute_position(capture.target.position, chunk_span);
    const auto approach = target - from;
    const double distance = glm::length(approach);
    const auto arrival = distance > 1e-3 ? approach * (double(latch_speed) / distance) : glm::dvec3(0);
    chunks::local_frame frame{{}, from + glm::dvec3(capture.from.linear_velocity) * (seconds * h10) + approach * h01 +
                                      arrival * (seconds * h11)};
    chunks::rebase(frame, chunk_span);
    const float start_heading = heading_of(capture.from.rotation * glm::vec3(1, 0, 0));
    const double turn = std::remainder(double(capture.target.heading) - start_heading, 2 * JPH::JPH_PI);
    const double turned = double(heading_rate(capture.from.angular_velocity)) * seconds * h10 + turn * h01;
    const auto orientation = heading_rotation(float(start_heading + turned));
    if (!capture_clear(frame, orientation)) {
      docking.reset();
      stop_hull(JPH::EMotionType::Dynamic);
    } else {
      state.linear_velocity = (local(frame) - local(state.position)) / tick_seconds;
      const auto turn = glm::conjugate(state.rotation) * orientation;
      state.angular_velocity = {0, 2 * std::atan2(turn.y, turn.w) / tick_seconds, 0};
      state.position = frame;
      state.rotation = orientation;
      bodies().SetPositionAndRotation(hull_id, fp(local(frame)), rotation(orientation), JPH::EActivation::DontActivate);
      if (capture.tick == capture.ticks) {
        docking.reset();
        berthed = true;
      }
    }
    ++state.tick;
  }

  bool release_berth() {
    if (!berthed || walker || gap_to_unready() < stop_margin) return false;
    for (const auto id : berth_fixtures) remove(id);
    berth_fixtures.clear();
    stop_hull(JPH::EMotionType::Dynamic);
    berthed = false;
    return true;
  }

  void install_berth_fixtures(const std::span<const fixture> items, const glm::vec3 cabin_origin) {
    if (!berthed) utils::error{}("submarine_coop berth: fixtures installed while the hull is not berthed");
    if (!berth_fixtures.empty()) utils::error{}("submarine_coop berth: {} fixtures are already installed", berth_fixtures.size());
    if (items.size() > berth_fixture_slots)
      utils::error{}("submarine_coop berth: {} fixtures exceed {} body slots", items.size(), berth_fixture_slots);
    const auto cabin = local(state.position) + state.rotation * cabin_origin;
    for (const auto& item : items) {
      const JPH::BodyCreationSettings settings(new JPH::BoxShape(fp(item.half), .012f),
          fp(cabin + state.rotation * item.centre), rotation(state.rotation), JPH::EMotionType::Static, rock_layer);
      const auto id = bodies().CreateAndAddBody(settings, JPH::EActivation::DontActivate);
      if (id.IsInvalid()) utils::error{}("submarine_coop berth: fixture {} could not be published", berth_fixtures.size());
      berth_fixtures.push_back(id);
    }
  }

  bool enter_outpost(const outpost_walker& pose) {
    if (!berthed || walker || !ready(pose.feet, 2.0)) return false;
    constexpr float radius = .29f, cylinder = .58f;
    const auto shape = kinesis::capsule_at_feet(radius, cylinder, radius + cylinder);
    const auto broad_filter = physics.GetDefaultBroadPhaseLayerFilter(hull_layer);
    const auto layer_filter = physics.GetDefaultLayerFilter(hull_layer);
    const auto p = fp(local(pose.feet));
    JPH::AllHitCollisionCollector<JPH::CollideShapeCollector> overlap;
    physics.GetNarrowPhaseQuery().CollideShape(shape.get(), JPH::Vec3::sOne(),
        JPH::RMat44::sTranslation(p + shape->GetCenterOfMass()), {}, p, overlap, broad_filter, layer_filter);
    // The capsule may already share a contact with the matching threshold floor.
    // Jolt's skin allows that shallow contact on either side of the handoff.
    for (const auto& hit : overlap.mHits) {
      if (hit.mPenetrationDepth > .026f) return false;
    }
    kinesis::character_desc settings;
    settings.name = "outpost walker";
    settings.shape = shape;
    settings.layer = hull_layer;
    settings.padding = .018f;
    settings.support_height = radius;
    pedestrian = kinesis::character(space, settings, kinesis::jolt::to_glm(p), kinesis::jolt::to_glm(JPH::Quat::sIdentity()),
                                    stepping);
    // Контакты заново — уже с направлением хода, с которым он вошёл.
    pedestrian->SetLinearVelocity(fp(pose.velocity));
    pedestrian.refresh(stepping);
    walker = pose;
    return true;
  }

  void walk_outpost(const float forward, const float right, const float turn_delta, const float pitch_delta) {
    if (!walker) return;
    walker->heading = std::remainder(walker->heading + turn_delta, 2 * JPH::JPH_PI);
    walker->pitch = std::clamp(walker->pitch + pitch_delta, -1.43f, 1.43f);
    const auto heading = heading_direction(walker->heading);
    const auto requested = heading * forward + starboard_of(heading) * right;
    const auto desired = clamp_length(requested, 1.0f) * 2.65f;
    glm::vec3 previous{walker->velocity.x, 0, walker->velocity.z};
    auto velocity = previous + clamp_length(desired - previous, 15 * tick_seconds);
    const float speed = glm::length(velocity);
    if (speed > .01f) {
      // Keep the walking capsule on a deck near open shafts and the wet end of the lock.
      auto ahead = walker->feet;
      ahead.position += glm::dvec3(velocity * (tick_seconds + .24f / speed) + glm::vec3(0, .28f, 0));
      chunks::rebase(ahead, chunk_span);
      if (!ready(ahead, 2.0) || !surface_hit(local(ahead), {0, -.92f, 0})) velocity = glm::vec3(0);
    }
    const auto gravity = physics.GetGravity();
    const float fall_speed = pedestrian->IsSupported() ? pedestrian->GetGroundVelocity().GetY() :
                                                        pedestrian->GetLinearVelocity().GetY();
    pedestrian->SetLinearVelocity(fp(velocity) + JPH::Vec3(0, fall_speed + gravity.GetY() * tick_seconds, 0));
    pedestrian.update(stepping, tick_seconds, kinesis::jolt::to_glm(gravity), .34f, .3f);
    walker->feet = space.address(vector(JPH::Vec3(pedestrian->GetPosition())));
    walker->velocity = vector(pedestrian->GetLinearVelocity());
  }
};

simulation::simulation(const devils_engine::kinesis::runtime&, gn09_next::runtime& world, const uint64_t seed, const launch_site& start,
                       const chunks::chunk_window window, const std::span<const glm::vec3> hull_form)
    : impl_(std::make_unique<implementation>(world, seed, start, window, hull_form)) {}
simulation::~simulation() = default;

chunks::generator_factory simulation::factory() {
  return impl_->world.factory(impl_->seed, [state = impl_.get()](const originator::generator_result& chunk,
                                                               chunks::chunk_mesh& mesh) {
    // A failure of cook is a critical error on the worker thread: utils::error logs it and the process stops there.
    mesh.deliver = [state, cooked = cook(mesh.key, chunk)] { state->delivered.push_back(cooked); };
  });
}

void simulation::tick(const helm& controls) { impl_->step(controls); }
const std::vector<chunk_key>& simulation::published() const { return impl_->published; }
const std::vector<hull_impact>& simulation::impacts() const { return impl_->impacts; }
void simulation::script_publication(const std::span<const chunk_key> keys) {
  if (impl_->scripted) utils::error{}("submarine_coop tick {}: the publication of the next tick is already scripted", impl_->state.tick);
  impl_->scripted.emplace(keys.begin(), keys.end());
}
bool simulation::delivered(const std::span<const chunk_key> keys) const {
  return std::ranges::all_of(keys, [this](const chunk_key& key) {
    return std::ranges::contains(impl_->delivered, key, &cooked_chunk::key);
  });
}
chunk_key simulation::window_centre() const { return impl_->window.centre; }
const hull_state& simulation::hull() const { return impl_->state; }
const physics_stats& simulation::stats() const { return impl_->stats; }
const std::vector<std::array<glm::vec3, 3>>& simulation::hull_triangles() const { return impl_->triangles; }

bool simulation::can_berth(const launch_site& target) const { return impl_->can_berth(target); }
bool simulation::capturing() const { return impl_->docking.has_value(); }
bool simulation::berthed() const { return impl_->berthed; }
bool simulation::begin_berth(const launch_site& target) { return impl_->begin_berth(target); }
bool simulation::release_berth() { return impl_->release_berth(); }
void simulation::install_berth_fixtures(const std::span<const fixture> items, const glm::vec3 cabin_origin) {
  impl_->install_berth_fixtures(items, cabin_origin);
}
bool simulation::enter_outpost(const outpost_walker& pose) { return impl_->enter_outpost(pose); }
void simulation::leave_outpost() {
  impl_->pedestrian.reset();
  impl_->walker.reset();
}
void simulation::walk_outpost(const float forward, const float right, const float turn_delta, const float pitch_delta) {
  impl_->walk_outpost(forward, right, turn_delta, pitch_delta);
}
const std::optional<outpost_walker>& simulation::walker() const { return impl_->walker; }
chunk_key simulation::stream_centre() const { return impl_->stream_centre(); }
chunk_key simulation::move_window() { return impl_->move_window(); }

float simulation::camera_fraction(const glm::vec3& offset) const {
  const auto hit = impl_->surface_hit(impl_->local(hull().position), offset);
  return hit ? std::clamp(*hit - 0.25f / glm::length(offset), 0.0f, 1.0f) : 1.0f;
}

std::optional<glm::dvec3> simulation::echo(const glm::vec3& offset) const {
  if (!stats().launched) return std::nullopt;
  const auto hit = impl_->surface_hit(impl_->local(hull().position), offset);
  if (!hit) return std::nullopt;
  return chunks::absolute_position(hull().position, chunk_span) + glm::dvec3(*hit * offset);
}


}
