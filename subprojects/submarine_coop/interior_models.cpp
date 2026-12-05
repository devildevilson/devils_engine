#include "interior_models.h"

#include <array>
#include <cmath>
#include <numbers>

namespace submarine_coop::interior {
namespace {

namespace pv = devils_engine::phy03::primitive_view;
using vertices = std::vector<pv::vertex>;
constexpr float tau = 2 * std::numbers::pi_v<float>;

JPH::Vec3 fp(const glm::vec3 v) { return {v.x, v.y, v.z}; }

void triangle(vertices& mesh, const glm::vec3 a, const glm::vec3 b, const glm::vec3 c, const uint32_t colour) {
  const auto tint = glm::vec4(pv::tint_from_rgb(colour), 0);
  for (const auto p : {a, b, c}) mesh.push_back({glm::vec4(p, 1), tint});
}

void bar(vertices& mesh, const glm::vec3 start, const glm::vec3 end, const float radius, const uint32_t colour) {
  constexpr int sides = 12;
  const auto axis = glm::normalize(end - start);
  const auto reference = std::abs(axis.y) < .9f ? glm::vec3(0, 1, 0) : glm::vec3(0, 0, 1);
  const auto u = radius * glm::normalize(glm::cross(axis, reference));
  const auto v = glm::cross(axis, u);
  const auto tint = pv::tint_from_rgb(colour);
  const auto light = glm::normalize(glm::vec3(-.43f, .82f, .36f));
  for (int i = 0; i < sides; ++i) {
    const float a = tau * i / sides;
    const float b = tau * (i + 1) / sides;
    const auto p = u * std::cos(a) + v * std::sin(a);
    const auto q = u * std::cos(b) + v * std::sin(b);
    const float lit = .47f + .53f * std::max(0.0f, glm::dot(light, glm::normalize(p + q)));
    const auto shade = glm::vec4(tint * lit, 0);
    for (const auto point : {start + p, start + q, end + q, start + p, end + q, end + p})
      mesh.push_back({glm::vec4(point, 1), shade});
    triangle(mesh, start, start + q, start + p, colour);
    triangle(mesh, end, end + p, end + q, colour);
  }
}

struct equipment {
  vertices& mesh;
  const surface& face;
  glm::vec3 normal;

  glm::vec3 at(const glm::vec2 uv, const float height) const { return face.point(uv) + normal * height; }

  void block(const rect area, const float depth, const float thickness, const uint32_t colour) const {
    const auto half = (glm::abs(face.across) * area.w + glm::abs(face.down) * area.h + glm::abs(normal) * thickness) * .5f;
    pv::append(mesh, pv::make_box(fp(half)), {fp(at(area.centre(), depth))}, colour);
  }

  void pin(const glm::vec2 p, const float depth, const float thickness, const float radius, const uint32_t colour) const {
    const auto centre = at(p, depth);
    bar(mesh, centre - normal * (thickness * .5f), centre + normal * (thickness * .5f), radius, colour);
  }

  void cursor(const glm::vec2 p, const float depth) const {
    if (p.x < .018f || p.x > .982f || p.y < .018f || p.y > .982f) return;
    block({p.x - .009f, p.y - .0015f, .018f, .003f}, depth, .001f, 0xffdb93);
    block({p.x - .0015f, p.y - .009f, .003f, .018f}, depth, .001f, 0xffdb93);
  }
};

void wiring(const equipment& board, const std::span<const glm::vec2> path, const float depth, const uint32_t colour) {
  for (size_t i = 1; i < path.size(); ++i)
    bar(board.mesh, board.at(path[i - 1], depth), board.at(path[i], depth), .007f, colour);
}

void spark_and_flame(const equipment& board, const cabin_state& state) {
  for (size_t i = 0; i < layout::modules.size(); ++i) {
    const auto condition = state.ship.breaker.condition[i];
    const auto base = layout::modules[i].centre();
    if (condition == fault::arcing) {
      for (uint32_t item = 0; item < 6; ++item) {
        const auto age = (state.tick + 19 * item) % 43;
        if (age > 13) continue;
        const float phase = float(age) / 13;
        const float dx = (float(item) - 2.6f) * .030f * phase;
        const auto p = base + glm::vec2(dx, -.11f * phase);
        const auto edge = glm::vec2(.006f + .010f * phase, -.015f);
        triangle(board.mesh, board.at(p, .104f), board.at(p + edge, .122f),
                 board.at(p + glm::vec2(.008f, .003f), .109f), 0xc7edff);
      }
    } else if (condition == fault::burning) {
      for (int tongue = -2; tongue <= 2; ++tongue) {
        const float phase = float(state.tick) * .19f + tongue * 2.42f;
        const auto foot = base + glm::vec2(tongue * .035f, .05f);
        const auto left = board.at(foot + glm::vec2(-.023f, 0), .104f);
        const auto right = board.at(foot + glm::vec2(.024f, .010f), .104f);
        const auto tip = board.at(foot + glm::vec2(.021f * std::sin(phase), -.12f - .045f * std::cos(phase)), .132f);
        triangle(board.mesh, left, right, tip, 0xf26336);
        triangle(board.mesh, (left + right) * .5f, right, glm::mix(right, tip, .63f), 0xffc367);
      }
    }
  }
}

void draw_breaker(vertices& mesh, const cabin_state& state, const operator_state& hands, const bool focused) {
  const auto& face = station_surface(station_id::breaker);
  const equipment board{mesh, face, face.normal()};
  const auto& breaker = state.ship.breaker;
  const auto& work = state.crew.work;
  board.block({.02f, .018f, .96f, .964f}, .004f, .018f, 0x29322f);
  board.block({.047f, .048f, .906f, .896f}, .015f, .012f, 0x45524b);
  for (const float x : {.018f, .951f}) board.block({x, .025f, .031f, .95f}, .030f, .047f, 0x87918b);
  for (const float y : {.025f, .946f}) board.block({.049f, y, .902f, .029f}, .030f, .047f, 0x87918b);
  for (const float x : {.029f, .967f})
    for (const float y : {.053f, .929f}) board.pin({x, y}, .060f, .013f, .009f, 0xb9b5a6);

  board.block({.076f, .271f, .848f, .045f}, .021f, .023f, 0x9aa39a);
  board.block({.076f, .635f, .848f, .043f}, .021f, .023f, 0x9aa39a);
  const std::array route{glm::vec2(.290f, .765f), glm::vec2(.294f, .877f), glm::vec2(.334f, .895f), glm::vec2(.568f, .895f)};
  wiring(board, route, .040f, 0xb69f59);
  constexpr std::array<uint32_t, 3> cable_colour{0xc77649, 0x829ba5, 0xcdb15c};
  for (size_t n = 0; n < cable_colour.size(); ++n) {
    const float x = .411f + .085f * n;
    const float cable_end = .642f + .083f * n;
    const std::array cable{glm::vec2(x, .384f), glm::vec2(x, .447f), glm::vec2(cable_end, .47f), glm::vec2(cable_end, .547f)};
    wiring(board, cable, .043f, cable_colour[n]);
  }

  board.block({.347f, .186f, .305f, .236f}, .044f, .045f, 0xc5c5aa);
  board.block({.360f, .245f, .282f, .099f}, .070f, .016f, 0x343b37);
  for (size_t i = 0; i < 3; ++i) {
    const float x = .38f + .089f * i;
    const bool tripped = i == 1 && breaker.condition[0] != fault::fixed;
    board.block({x, tripped ? .294f : .257f, .060f, .048f}, .084f, .022f, tripped ? 0xa07447 : 0xa2ac9f);
    board.pin({x + .030f, .216f}, .070f, .011f, .009f, 0x6d7469);
    board.pin({x + .030f, .380f}, .070f, .011f, .009f, 0x6d7469);
  }

  board.block({.101f, .516f, .325f, .317f}, .038f, .038f, 0x28312e);
  const bool scorched = breaker.condition[1] != fault::fixed;
  board.block({.143f, .552f, .242f, .227f}, .065f, .070f, scorched ? 0x3f3229 : 0xa57e48);
  for (int row = 0; row < 4; ++row)
    board.block({.166f, .584f + row * .039f, .130f, .015f}, .103f, .008f, scorched ? 0x604332 : 0xd7a55e);
  board.pin({.343f, .602f}, .105f, .014f, .009f, scorched ? 0x764832 : 0x89d7a8);

  const bool terminal_damaged = breaker.condition[2] != fault::fixed;
  board.block({.581f, .517f, .305f, .319f}, .036f, .029f, 0x242e2d);
  for (size_t n = 0; n < cable_colour.size(); ++n) {
    const float x = .607f + .083f * n;
    board.block({x, .551f, .071f, .238f}, .063f, .055f, terminal_damaged && n == 1 ? 0x49342c : 0xa5a38a);
    board.pin({x + .035f, .609f}, .095f, .013f, .012f, 0x888f80);
    board.pin({x + .035f, .729f}, .095f, .013f, .012f, 0x888f80);
    const std::array exit{glm::vec2(x + .035f, .785f), glm::vec2(x + .035f, .871f), glm::vec2(x + .053f, .928f)};
    wiring(board, exit, .051f, cable_colour[n]);
    board.pin({x + .053f, .926f}, .070f, .024f, .014f, 0x353b37);
  }
  spark_and_flame(board, state);

  if (!focused) return;
  if (work.kind != work_kind::none) {
    const auto area = layout::modules[size_t(work.module)];
    const float travel = .052f * std::sin(float(work.age) * .21f);
    const auto tip = board.at(area.centre() + glm::vec2(travel, .025f), .097f);
    const auto grip = tip + face.across * .12f + face.down * .13f + board.normal * .062f;
    bar(mesh, tip, grip, .008f, work.kind == work_kind::extinguish ? 0x869a96 : 0xa5aa9f);
    bar(mesh, glm::mix(tip, grip, .51f), grip, .022f, work.kind == work_kind::extinguish ? 0xba5842 : 0x56696b);
  } else {
    for (const auto area : layout::modules) {
      if (!area.contains(hands.cursor)) continue;
      board.block({area.x, area.y, .029f, .008f}, .115f, .004f, 0xf3ba69);
      board.block({area.x + area.w - .029f, area.y + area.h - .008f, .029f, .008f}, .115f, .004f, 0xf3ba69);
    }
    board.cursor(hands.cursor, .127f);
  }
}

void draw_optic_mount(const equipment& stand, const rect area, const glm::vec2 aim, const bool telescope, const bool hovered) {
  const auto centre = area.centre();
  const auto up = glm::vec3(0, 1, 0);
  const auto side = glm::normalize(stand.face.across);
  const auto hub = stand.at(centre, -.127f);
  const auto forward = glm::normalize(stand.normal * std::cos(aim.x) - side * std::sin(aim.x) + up * std::sin(aim.y));
  const auto axle = glm::normalize(glm::cross(forward, up));
  const auto tube = telescope ? 0x98a096 : 0x798a89;
  bar(stand.mesh, hub - up * .38f, hub + up * (telescope ? .92f : .25f), telescope ? .059f : .084f, tube);
  for (const float y : {-.32f, .16f})
    bar(stand.mesh, hub + up * y, hub + up * (y + .049f), telescope ? .086f : .104f, 0x566969);
  bar(stand.mesh, hub - stand.normal * .03f, hub + forward * .159f, telescope ? .079f : .106f, tube);
  bar(stand.mesh, hub + forward * .148f, hub + forward * .185f, telescope ? .089f : .110f, hovered ? 0xd3a867 : 0x343b37);
  bar(stand.mesh, hub + forward * .181f, hub + forward * .192f, telescope ? .064f : .078f, 0x344f59);
  bar(stand.mesh, hub + forward * .191f, hub + forward * .194f, telescope ? .047f : .049f, hovered ? 0x9cc9d0 : 0x638b97);

  const auto handle_centre = hub + forward * .085f - up * (telescope ? .108f : .074f);
  const auto span = telescope ? .238f : .192f;
  bar(stand.mesh, handle_centre - axle * span, handle_centre + axle * span, .023f, 0x8d9c94);
  for (const float hand : {-1.0f, 1.0f}) {
    const auto grip = handle_centre + axle * (hand * span);
    bar(stand.mesh, grip, grip - up * .139f, .029f, hovered ? 0x9a784b : 0x353f3d);
    for (int ring = 1; ring < 5; ++ring) {
      const auto p = grip - up * (.026f * ring);
      bar(stand.mesh, p, p - up * .008f, .032f, 0x56615a);
    }
  }
}

void draw_optics(vertices& mesh, const cabin_state& state, const operator_state& hands, const bool focused) {
  const auto& face = station_surface(station_id::optics);
  const equipment stand{mesh, face, face.normal()};
  stand.block({.04f, .055f, .92f, .904f}, -.186f, .035f, 0x4c5d5c);
  stand.block({.04f, .866f, .92f, .08f}, -.114f, .160f, 0x616f6d);
  stand.block({.510f, .085f, .024f, .77f}, -.154f, .036f, 0x263a3f);
  for (const float x : {.07f, .927f})
    for (const float y : {.09f, .85f}) stand.pin({x, y}, -.156f, .012f, .015f, 0x9c9f8e);
  const auto& optics = state.ship.optics;
  draw_optic_mount(stand, layout::scope, optics.aim[0], true, focused && layout::scope.contains(hands.cursor));
  draw_optic_mount(stand, layout::turret, optics.aim[1], false, focused && layout::turret.contains(hands.cursor));
  if (focused) stand.cursor(hands.cursor, .102f);
}

}

void draw_equipment(vertices& mesh, const cabin_state& state, const operator_state& hands, const bool overview) {
  const auto& crew = state.crew;
  draw_breaker(mesh, state, hands, !overview && crew.focused == station_id::breaker);
  draw_optics(mesh, state, hands, !overview && crew.focused == station_id::optics && !crew.remote);
}

}
