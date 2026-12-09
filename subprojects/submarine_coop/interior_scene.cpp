#include "interior_scene.h"

#include <algorithm>

#include "frame.h"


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

optic_pose remote_view(const optics_system& optics, const optic_mounts& mounts) {
  const auto aim = optics.aim[optics.device()];
  const float cp = std::cos(aim.y);
  return {optics.periscope ? mounts.periscope : mounts.head,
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
  const auto optic = remote_view(optics, state.optics);
  for (auto& vertex : mesh) {
    const auto from_eye = glm::vec3(vertex.position) - optic.eye;
    const float distance = glm::length(from_eye);
    if (distance < .03f || distance > 10) continue;
    const float cone = std::clamp((glm::dot(from_eye / distance, optic.direction) - .87f) * 12, 0.0f, 1.0f);
    const auto rgb = glm::min(glm::vec3(1), glm::vec3(vertex.color) * (1 + .85f * cone / (1 + .07f * distance)));
    vertex.color = {rgb, vertex.color.a};
  }
}

cabin_mesh::cabin_mesh()
  : cargo_mesh_(pv::make_box(fp(cargo_half_extent()))),
    cargo_band_(pv::make_box({.034f, .362f, .362f})),
    actor_mesh_(pv::make_round({phy::primitive::capsule, {.275f, .57f, .275f}, 0})),
    lamp_mesh_(pv::make_box(JPH::Vec3::sReplicate(.04f))) {
  const auto& shapes = devils_engine::kinesis::prototype_doll::shapes();
  for (size_t i = 0; i < boat::limb_count; ++i) {
    const auto& shape = shapes[i];
    const float r = shape.size.x;
    using form = devils_engine::kinesis::prototype_doll::form;
    const auto half = shape.kind == form::box ? shape.size : shape.kind == form::sphere ? glm::vec3(r) : glm::vec3(r, shape.size.y + r, r);
    limb_meshes_[i] = pv::make_box(fp(half));
  }
}

void cabin_mesh::build_structure(const structure_view& view, const bool overview) {
  const auto& set = view.layout;
  const auto& grid = set.plating;
  structure_.clear();
  const auto cabin = [](const JPH::Vec3 p) { return cabin_from_set(glm::vec3(p.GetX(), p.GetY(), p.GetZ())); };
  // Shaded like pv::append: the face's normal into the room against a light from above.
  const auto light = glm::normalize(glm::vec3(-.43f, .82f, .36f));
  const auto shaded = [&](const glm::vec3 inward, const uint32_t rgb) {
    const float lit = .46f + .54f * std::max(0.0f, glm::dot(glm::normalize(inward), light));
    return glm::vec4(pv::tint_from_rgb(rgb) * lit, 0);
  };
  const auto triangle = [&](const glm::vec3 a, const glm::vec3 b, const glm::vec3 c, const glm::vec4 color) {
    for (const auto p : {a, b, c}) structure_.push_back({glm::vec4(p, 1), color});
  };
  // The plating: consecutive cells of a row in the same state are one quad, as in the collision. A hole is not drawn.
  constexpr std::array<uint32_t, 4> plating_paint{0x5f7277, 0x7f8670, 0xc9a957, 0};
  std::optional<boat::tile> first, last;
  const auto emit = [&] {
    if (!first) return;
    const auto state = boat::cell_state(view.plating, *first);
    const auto a = grid.corners(*first), b = grid.corners(*last);
    const auto inward = -cabin(grid.outward(*first));
    // From above the overview sees into the rooms: the ceiling and the upper hull are left out.
    if (!(overview && inward.y < -.5f)) {
      const auto color = shaded(inward, plating_paint[size_t(state)]);
      const auto p0 = cabin(a[0]), p1 = cabin(b[1]), p2 = cabin(b[2]), p3 = cabin(a[3]);
      triangle(p0, p1, p2, color);
      triangle(p0, p2, p3, color);
    }
    first.reset();
  };
  for (size_t i = 0; i < grid.size(); ++i) {
    const auto cell = boat::tile(i);
    const auto state = boat::cell_state(view.plating, cell);
    const bool continues = first && state == boat::cell_state(view.plating, *first) &&
                           grid.place(cell).row == grid.place(*last).row && grid.place(cell).strip == grid.place(*last).strip;
    if (!continues) emit();
    if (state == boat::plating::holed) continue;
    if (!first) first = cell;
    last = cell;
  }
  emit();
  // The deck over the bilge.
  constexpr uint32_t deck_paint = 0x4a585a;
  for (const auto& face : set.shell) {
    const auto a = cabin(face[0]), b = cabin(face[1]), c = cabin(face[2]), d = cabin(face[3]);
    const auto color = shaded(glm::vec3(0, 1, 0), deck_paint);
    triangle(a, b, c, color);
    if (glm::length(glm::cross(c - a, d - a)) > 1e-6f) triangle(a, c, d, color);
  }
  const auto box = [&](const boat::box& item, const uint32_t rgb) {
    const auto centre = cabin(item.centre);
    const auto rotation = cabin_from_set(glm::quat::wxyz(item.rotation.GetW(), item.rotation.GetX(), item.rotation.GetY(),
                                                         item.rotation.GetZ()));
    pv::append(structure_, pv::make_box(item.half), {fp(centre), fp(rotation)}, rgb);
  };
  for (const auto& item : set.fixtures) box(item, item.rgb);
  for (const auto& item : set.devices) {
    if (item && item->collision) box(item->model, item->model.rgb);
  }
  constexpr uint32_t shutter_paint = 0x7b8b8f;
  for (size_t i = 0; i < set.passages.size(); ++i) {
    if (!view.openings.open[i]) box(set.passages[i].shutter(), shutter_paint);
  }
  constexpr uint32_t sheet_paint = 0x6e7a73;
  for (size_t i = 0; i < set.panels.size(); ++i) {
    if (view.sheets.state[i] != boat::panel_state::laid) continue;
    const auto& contour = set.panels[i].contour;
    for (size_t k = 1; k + 1 < contour.size(); ++k)
      triangle(cabin(contour[0]), cabin(contour[k]), cabin(contour[k + 1]), shaded(glm::vec3(0, 1, 0), sheet_paint));
  }
  for (const auto& face : stations()) {
    if (face.id == station_id::rail || face.id == station_id::breaker || face.id == station_id::optics) continue;
    const auto normal = face.normal();
    const auto bezel = glm::abs(face.across + face.down) * .5f + glm::vec3(.016f) * (1.0f - glm::abs(normal));
    painted_box(structure_, face.point(glm::vec2(.5f)) - normal * .018f, bezel + glm::abs(normal) * .011f, 0x26363d);
  }
}

const vertices& cabin_mesh::update(const cabin_state& state, const structure_view& structure, const operator_state& hands,
                                   const bool overview) {
  const auto& crew = state.crew;
  if (built_version_ != structure.version || built_overview_ != overview) {
    build_structure(structure, overview);
    built_version_ = structure.version;
    built_overview_ = overview;
  }
  frame_ = structure_;
  if (state.cargo_aboard) {
    const phy::transform cargo{fp(state.cargo_centre), fp(state.cargo_rotation)};
    pv::append(frame_, cargo_mesh_, cargo, 0xc9964d);
    for (const float x : {-.20f, .20f}) {
      const auto offset = cargo.rotation * JPH::Vec3(x, 0, 0);
      pv::append(frame_, cargo_band_, {cargo.position + offset, cargo.rotation}, 0x584334);
    }
  }
  draw_equipment(frame_, state, hands, overview);
  draw_water(structure);
  draw_lamps(structure, state);
  if (overview && crew.aboard) {
    draw_figure(state.figure, crew.feet);
  } else if (crew.remote) {
    illuminate_optics(frame_, state);
  } else if (crew.aboard && (crew.focused == station_id::none || crew.focused == station_id::rail)) {
    draw_reticle(crew, crew.aimed_at != station_id::none || state.structure_aim);
  }
  return frame_;
}

// The crew member from outside: the walking body as its capsule, the swimmer, the doll and the rising as the doll's limbs
// (colours of the PHY03 doll: cloth, skin, trousers).
void cabin_mesh::draw_figure(const interior::crew_figure& figure, const glm::vec3 feet) {
  if (figure.mode == boat::crew_mode::upright && !figure.swimming) {
    pv::append(frame_, actor_mesh_, {fp(feet + glm::vec3(0, .85f, 0))}, 0x63bfb6);
    return;
  }
  constexpr uint32_t cloth = 0x427d9c, skin = 0xe7a978, leg = 0x344956;
  constexpr std::array<uint32_t, boat::limb_count> paint{leg, cloth, skin, cloth, skin, cloth, skin, leg, leg, leg, leg};
  for (size_t i = 0; i < boat::limb_count; ++i)
    pv::append(frame_, limb_meshes_[i], {fp(figure.limbs[i].position), fp(figure.limbs[i].rotation)}, paint[i]);
}

// The set's indicator lamps, lit while their device runs, and the dock collar while the boat is latched.
void cabin_mesh::draw_lamps(const structure_view& structure, const interior::cabin_state& state) {
  constexpr uint32_t lit = 0x9cf2b0, dark = 0x2d3a36;
  const auto& lamps = structure.layout.indicators;
  for (size_t i = 0; i < lamps.size() && i < state.lamps.size(); ++i) {
    const auto at = cabin_from_set(glm::vec3(lamps[i].centre.GetX(), lamps[i].centre.GetY(), lamps[i].centre.GetZ()));
    pv::append(frame_, lamp_mesh_, {fp(at)}, state.lamps[i] ? lit : dark);
  }
  for (const auto& box : state.collar) pv::append(frame_, pv::make_box(fp(box.half)), {fp(box.centre)}, box.paint);
}

void cabin_mesh::draw_water(const structure_view& structure) {
  const auto& set = structure.layout;
  const auto& water = structure.water;
  const auto cabin = [](const JPH::Vec3 p) { return cabin_from_set(glm::vec3(p.GetX(), p.GetY(), p.GetZ())); };
  // The surface of each room's water, seen from above and from below alike.
  constexpr uint32_t surface_paint = 0x2f7f98;
  constexpr float shown_level = .01f;
  const auto colour = glm::vec4(pv::tint_from_rgb(surface_paint), 0);
  for (size_t i = 0; i < set.compartments.size(); ++i) {
    const auto& room = set.compartments[i];
    const float level = water.level(boat::region(i));
    if (level < shown_level) continue;
    const float y = room.floor + std::min(level, room.top - room.floor);
    std::vector<std::vector<JPH::Vec3>> outlines;
    if (room.mesh) outlines = room.mesh->section(y);
    else outlines.push_back({{room.x_min, 0, room.z_min}, {room.x_max, 0, room.z_min}, {room.x_max, 0, room.z_max},
                             {room.x_min, 0, room.z_max}});
    for (const auto& outline : outlines) {
      for (size_t k = 1; k + 1 < outline.size(); ++k) {
        for (const auto& p : {outline[0], outline[k], outline[k + 1]})
          frame_.push_back({glm::vec4(cabin(JPH::Vec3(p.GetX(), y, p.GetZ())), 1), colour});
      }
    }
  }
  // Jets: a box along the free path, as wide as the cone halfway. Spray is not drawn.
  constexpr uint32_t jet_paint = 0xa8dcea;
  for (const auto& stream : water.jets()) {
    if (stream.spray || stream.length <= 0) continue;
    const float half = stream.length / 2;
    const float width = stream.width(half);
    const auto middle = cabin(stream.centre(half));
    const auto rotation = JPH::Quat::sFromTo(JPH::Vec3::sAxisZ(), fp(cabin(stream.axis)).Normalized());
    pv::append(frame_, pv::make_box(JPH::Vec3(width, width, half)), {fp(middle), rotation}, jet_paint);
  }
}

void cabin_mesh::draw_reticle(const crew_state& crew, const bool aiming) {
  const auto view = crew.view_direction;
  const auto right = glm::normalize(glm::cross(view, glm::vec3(0, 1, 0)));
  const auto up = glm::cross(right, view);
  const auto p = crew.eye + view * .16f;
  const glm::vec3 across = right * (aiming ? .002f : .0009f);
  const glm::vec3 tall = up * .00095f;
  quad(frame_, p - across + tall, p - across - tall, p + across - tall, p + across + tall,
       aiming ? 0xffcd78 : 0xbecbcc);
}


glm::vec3 station_camera::eye(const bool overview) const { return overview ? overview_eye : eye_; }

glm::vec3 station_camera::direction(const bool overview) const {
  return glm::normalize((overview ? overview_target : target_) - eye(overview));
}

void station_camera::update(const cabin_state& state, const bool overview, const float dt, const float aspect) {
  if (overview) return;
  const auto& crew = state.crew;
  if (crew.remote) {
    const auto optic = remote_view(state.ship.optics, state.optics);
    eye_ = optic.eye;
    target_ = optic.eye + optic.direction;
    return;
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
}


}
