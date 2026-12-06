#include "interior_scene.h"

#include <glm/ext/matrix_transform.hpp>

#include "interior_models.h"

namespace submarine_coop::interior {
namespace {

namespace pv = devils_engine::phy03::primitive_view;
namespace phy = devils_engine::phy03;

JPH::Vec3 fp(const glm::vec3 point) { return {point.x, point.y, point.z}; }
JPH::Quat fp(const glm::quat rotation) { return {rotation.x, rotation.y, rotation.z, rotation.w}; }

void quad(vertices& mesh, const glm::vec3 a, const glm::vec3 b, const glm::vec3 c, const glm::vec3 d,
          const uint32_t rgb) {
  const glm::vec4 color(pv::tint_from_rgb(rgb), 0);
  for (const auto p : {a, b, c, a, c, d}) mesh.push_back({glm::vec4(p, 1), color});
}

void painted_box(vertices& mesh, const glm::vec3 centre, const glm::vec3 half, const uint32_t color,
                 const bool grid = false) {
  pv::append(mesh, pv::make_box(fp(half)), {fp(centre)}, color, grid);
}


} // namespace

optic_pose remote_view(const optics_system& optics) {
  const auto aim = optics.aim[optics.device()];
  const float cp = std::cos(aim.y);
  return {optics.periscope ? glm::vec3(3.04f, 2.02f, .72f) : glm::vec3(2.28f, 2.20f, -.76f),
          {-std::cos(aim.x) * cp, std::sin(aim.y), -std::sin(aim.x) * cp}};
}

surface optic_glass(const optic_pose& optic) {
  const auto right = glm::normalize(glm::cross(optic.direction, glm::vec3(0, 1, 0)));
  const auto up = glm::cross(right, optic.direction);
  return {{optic.eye + optic.direction * .22f - right * .172f + up * .106f, right * .344f, -up * .212f},
          station_id::optics};
}

static void illuminate_optics(vertices& mesh, const cabin_state& state) {
  const auto& optics = state.ship.optics;
  if (!optics.light[optics.device()]) return;
  const auto optic = remote_view(optics);
  for (auto& vertex : mesh) {
    const auto from_eye = glm::vec3(vertex.position) - optic.eye;
    const float distance = glm::length(from_eye);
    if (distance < .03f || distance > 10) continue;
    const float cone = std::clamp((glm::dot(from_eye / distance, optic.direction) - .87f) * 12, 0.0f, 1.0f);
    const auto rgb = glm::min(glm::vec3(1), glm::vec3(vertex.color) * (1 + .85f * cone / (1 + .07f * distance)));
    vertex.color = {rgb, vertex.color.a};
  }
}

cabin_mesh::cabin_mesh(const bool floor_seams)
  : cargo_mesh_(pv::make_box(fp(cargo_half_extent()))),
    cargo_band_(pv::make_box({.034f, .362f, .362f})),
    actor_mesh_(pv::make_round({phy::primitive::capsule, {.275f, .57f, .275f}, 0})) {
  const auto& room = room_geometry();
  const auto& air = room.airlock;
  const auto paint = [](vertices& mesh, const fixture& item, const bool grid = false) {
    painted_box(mesh, item.centre, item.half, item.paint, grid);
  };
  for (const auto& item : room.fixtures) {
    if (item.ceiling) paint(overhead_, item);
    else paint(shell_, item, item.centre.y < 0);
  }
  for (const auto& item : air.flange) paint(shell_, item, item.centre.y < 0);
  for (const auto& item : air.flange) paint(flange_, item);
  for (const auto& item : air.station_frame) paint(station_frame_, item);
  for (const auto& item : room.lamps) paint(overhead_, item);
  for (const auto& item : room.trim) paint(shell_, item);
  if (floor_seams) {
    for (const auto& item : room.seams) paint(shell_, item);
  }

  for (const auto& face : stations()) {
    if (face.id == station_id::rail || face.id == station_id::breaker || face.id == station_id::optics) continue;
    const auto normal = face.normal();
    const auto bezel = glm::abs(face.across + face.down) * .5f + glm::vec3(.016f) * (1.0f - glm::abs(normal));
    painted_box(shell_, face.point(glm::vec2(.5f)) - normal * .018f,
                bezel + glm::abs(normal) * .011f, 0x26363d);
  }
}

const vertices& cabin_mesh::update(const cabin_state& state, const operator_state& hands, const bool overview) {
  const auto& crew = state.crew;
  frame_ = shell_;
  if (!overview) frame_.insert(frame_.end(), overhead_.begin(), overhead_.end());
  if (state.ship.airlock.hatch_opening < 1.0f) {
    const auto& hatch = airlock_geometry().shutter;
    const auto& handle = airlock_geometry().handle;
    const auto slide = glm::vec3(state.ship.airlock.hatch_opening * (hatch.half.x * 2 + .04f), 0, 0);
    painted_box(frame_, hatch.centre + slide, hatch.half, hatch.paint);
    painted_box(frame_, hatch.centre + slide + handle.centre, handle.half, handle.paint);
  }
  const phy::transform cargo{fp(state.cargo_centre), fp(state.cargo_rotation)};
  pv::append(frame_, cargo_mesh_, cargo, 0xc9964d);
  for (const float x : {-.20f, .20f}) {
    const auto offset = cargo.rotation * JPH::Vec3(x, 0, 0);
    pv::append(frame_, cargo_band_, {cargo.position + offset, cargo.rotation}, 0x584334);
  }
  draw_equipment(frame_, state, hands, overview);
  if (overview && crew.aboard) {
    pv::append(frame_, actor_mesh_, {fp(crew.feet + glm::vec3(0, .85f, 0))}, 0x63bfb6);
  } else if (crew.remote) {
    illuminate_optics(frame_, state);
  } else if (crew.aboard && (crew.focused == station_id::none || crew.focused == station_id::rail)) {
    draw_reticle(crew);
  }
  return frame_;
}

void cabin_mesh::draw_reticle(const crew_state& crew) {
  const auto view = crew.view_direction;
  const auto right = glm::normalize(glm::cross(view, glm::vec3(0, 1, 0)));
  const auto up = glm::cross(right, view);
  const auto p = crew.eye + view * .16f;
  const glm::vec3 across = right * (crew.aimed_at == station_id::none ? .0009f : .002f);
  const glm::vec3 tall = up * .00095f;
  quad(frame_, p - across + tall, p - across - tall, p + across - tall, p + across + tall,
       crew.aimed_at == station_id::none ? 0xbecbcc : 0xffcd78);
}


glm::vec3 station_camera::eye(const bool overview) const { return overview ? overview_eye : eye_; }

glm::vec3 station_camera::direction(const bool overview) const {
  return glm::normalize((overview ? glm::vec3(.1f, .45f, 0) : target_) - eye(overview));
}

glm::mat4 station_camera::view(const cabin_state& state, const bool overview, const float dt, const float aspect) {
  const glm::vec3 up{0, 1, 0};
  if (overview) {
    return glm::lookAtRH(overview_eye, glm::vec3(.1f, .45f, 0), up);
  }
  const auto& crew = state.crew;
  if (crew.remote) {
    const auto optic = remote_view(state.ship.optics);
    eye_ = optic.eye;
    target_ = optic.eye + optic.direction;
    return glm::lookAtRH(eye_, target_, up);
  }
  if (crew.focused == station_id::none || crew.focused == station_id::rail) {
    eye_ = crew.eye;
    target_ = crew.eye + crew.view_direction;
  } else {
    const auto& face = station_surface(crew.focused);
    auto centre = face.point(glm::vec2(.5f));
    const float frame_extent = std::max(glm::length(face.down), glm::length(face.across) / aspect);
    float range = std::max(.37f, frame_extent / (1.55f * std::tan(.625f)));
    if (crew.work.kind != work_kind::none) {
      centre = face.point(layout::modules[size_t(crew.work.module)].centre());
      range *= .79f;
    }
    const float blend = 1 - std::exp(-12 * dt);
    eye_ = glm::mix(eye_, centre + face.normal() * range, blend);
    target_ = glm::mix(target_, centre, blend);
  }
  return glm::lookAtRH(eye_, target_, up);
}


}
