#include "cabin_resources.h"
#include "interior_demo.h"
#include "sonar.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <iostream>
#include <numbers>

#include "devils_engine/utils/error.h"

namespace submarine_coop::interior {
namespace {

using devils_engine::utils::error;

// Points on the scripted screens (cabin/screens/*.lua): the second list row, the locker buttons, the power switch.
constexpr glm::vec2 second_row{.5f, .555f};
constexpr glm::vec2 take_button{.735f, .825f};
constexpr glm::vec2 put_button{.265f, .825f};
constexpr glm::vec2 power_switch{.5f, .79f};

// The cabin module installs the post table and the screen scripts once per process.
screen_scripts& scripts() {
  static const auto host = load_cabin(SUBMARINE_CABIN_RESOURCES);
  return *host;
}

void walk(local_crew& crew, const glm::vec2 target) {
  for (int i = 0; i < 300; ++i) {
    const auto& state = crew.state();
    if (glm::distance(glm::vec2(state.crew.feet.x, state.crew.feet.z), target) < .085f) {
      for (int wait = 0; wait < 16; ++wait) crew.step({});
      return;
    }
    crew.step(walk_to(state, target));
  }
  const auto p = crew.state().crew.feet;
  error{}("interior verify: could not walk to ({:.2f}, {:.2f}) from ({:.2f}, {:.2f})",
          target.x, target.y, p.x, p.z);
}

void open(local_crew& crew, const station_id station, const cabin_motion& motion = {}) {
  crew.step(look_at(crew.state(), station_surface(station).point(glm::vec2(.5f)), true), motion);
  if (crew.state().crew.focused != station)
    error{}("interior verify: could not focus {}", station_label(station));
}

void click(local_crew& crew, const glm::vec2 uv, const bool repair = false) {
  crew.step(point_at(crew.hands(), uv, repair), crew.state().motion);
}

void verify_captain(const jolt_runtime& physics) {
  cabin room(physics);
  local_crew crew(room, scripts());
  const auto& state = room.state();
  const auto helm_point = station_surface(station_id::captain).point(glm::vec2(.5f));
  const auto start_cargo = state.cargo_centre;
  crew.step(look_at(state, helm_point, true));
  if (state.crew.focused != station_id::none)
    error{}("interior verify: operated the helm from the aft passage");

  drive_mock drive;
  panel_replay replay;
  float peak = 0;
  double highest = -62.0;
  float left_course = 0;
  for (int i = 0; i < 710; ++i) {
    crew.step(replay.next(state, crew.hands()), drive.step(state.command()));
    peak = std::max(peak, state.motion.forward_speed);
    highest = std::max(highest, state.motion.position.y);
    left_course = std::min(left_course, state.motion.heading);
  }
  if (!state.crew.grounded || state.crew.feet.x < 2.10f || state.cargo_centre.x < start_cargo.x + .45f)
    error{}("interior verify: walk/push failed at actor X {:.2f}, cargo X {:.2f}", state.crew.feet.x, state.cargo_centre.x);
  if (state.crew.focused != station_id::captain || state.ship.helm.mode != helm_mode::manual ||
      state.ship.helm.thrust != 0 || state.ship.helm.vertical != 0 || state.command().brake ||
      !state.command().powered || !state.command().coast ||
      peak < 4.45f || highest < -61.6f || left_course > -.20f || state.motion.heading < .22f ||
      state.motion.forward_speed < .5f || state.motion.forward_speed > .92f * peak)
    error{}("interior verify: helm replay ended focus {}, mode {}, speed {:.2f}, peak {:.2f}, Y {:.2f}, course {:.2f}..{:.2f}",
            int(state.crew.focused), int(state.ship.helm.mode), state.motion.forward_speed, peak, highest,
            left_course, state.motion.heading);

  const auto click_helm = [&](const glm::vec2 p) { click(crew, p); };
  const auto lift_control = [](const float thrust) { return glm::vec2(layout::console().depth_track.centre().x, layout::manual_lift_y(thrust)); };
  const auto rise = lift_control(.76f);
  click_helm(rise);
  const auto lift = state.ship.helm.vertical;
  click_helm(layout::console().range_buttons.back().centre());
  click_helm(rise);
  if (state.ship.sonar.scale != sonar_ranges.size() - 1 || std::abs(state.ship.helm.vertical - lift) > .0001f ||
      std::abs(lift - .76f) > .001f)
    error{}("interior verify: sonar scale {} changed manual lift from {:.4f} to {:.4f}",
            state.ship.sonar.scale, lift, state.ship.helm.vertical);
  click_helm(lift_control(-1));
  if (state.ship.helm.vertical > -.999f) error{}("interior verify: the depth track could not command a full dive");
  click_helm(rise);
  click_helm(layout::console().thrust.point({.78f, .5f}));
  click_helm(layout::console().thrust.centre());
  if (state.ship.helm.thrust != 0 || state.ship.helm.vertical != lift || lift < .70f)
    error{}("interior verify: zeroing thrust changed the lift setting");
  click_helm(layout::console().thrust.point({.78f, .5f}));
  const auto forward = state.ship.helm.thrust;
  click_helm(lift_control(0));
  if (state.ship.helm.vertical != 0 || state.ship.helm.thrust != forward || forward < .40f)
    error{}("interior verify: zeroing lift changed the thrust setting");
  crew.step({.leave = true}, state.motion);
  if (state.crew.focused != station_id::none || state.command().thrust != forward)
    error{}("interior verify: leaving the helm dropped the published setting");

  walk(crew, {2.62f, -.91f});
  walk(crew, {2.62f, 1.40f});
  walk(crew, {4.35f, 1.40f});
  walk(crew, {4.35f, -.50f});
  if (glm::distance(state.crew.eye, helm_point) >= 1.60f)
    error{}("interior verify: rear console probe is outside reach");
  crew.step(look_at(state, helm_point, true));
  if (state.crew.focused != station_id::none)
    error{}("interior verify: operated the helm through the back of the console");

  ship_state north;
  north.helm.course = .20f;
  const auto turn = steer(north, {.heading = 2 * std::numbers::pi_v<float> - .20f}).rudder;
  if (turn < .8f) error{}("interior verify: compass chose the long turn across 0 degrees");
  std::cout << std::format("Helm: peak {:.2f} m/s, compass crossed north, reset each axis and coasted\n", peak);
}

void verify_hold() {
  drive_mock drive;
  ship_state ship;
  crew_state captain{.focused = station_id::captain};
  const auto order = [&](const verb what, const double value, const cabin_motion& motion) {
    return apply(ship, captain, {station_id::captain, what, 0, glm::dvec3(value, 0, 0)}, motion);
  };
  auto motion = drive.step({});
  order(verb::toggle_auto, 0, motion);
  drive.displace({.90f, .55f, .45f});
  for (int i = 0; i < 1100; ++i) motion = drive.step(steer(ship, motion));
  const float residual = glm::distance(motion.position, ship.helm.target_position);
  if (ship.helm.mode != helm_mode::holding || residual > .19f || std::abs(motion.forward_speed) > .10f)
    error{}("interior verify: position hold ended {:.3f} m away moving at {:.3f} m/s", residual, motion.forward_speed);
  if (order(verb::set_thrust, .6, motion) != command_result::refused || !ship.helm.automatic())
    error{}("interior verify: a manual axis changed the automatic mode");
  order(verb::toggle_auto, 0, motion);
  if (ship.helm.mode != helm_mode::manual) error{}("interior verify: the toggle did not release hold");
  std::cout << std::format("Position hold: returned to within {:.3f} m after a displacement on all axes\n", residual);
}

void verify_repairs(const jolt_runtime& physics) {
  cabin room(physics);
  local_crew crew(room, scripts());
  const auto& state = room.state();
  walk(crew, {-2.62f, .92f});
  drive_mock drive;
  drive.start_brake_trial();
  for (int i = 0; i < 150; ++i) crew.step({}, drive.step({}));
  open(crew, station_id::breaker, drive.step({}));
  click(crew, layout::modules[2].centre(), true);
  if (state.crew.work.kind != work_kind::none)
    error{}("interior verify: repaired a burning terminal");
  click(crew, layout::modules[0].centre(), true);
  for (uint32_t i = 0; i < repair_ticks; ++i) crew.step({}, drive.step({}));
  if (state.ship.breaker.condition[0] != fault::fixed || state.crew.focused != station_id::breaker)
    error{}("interior verify: a completed breaker repair did not return to inspection");
  click(crew, layout::modules[1].centre(), true);
  for (int i = 0; i < 75; ++i) crew.step({}, drive.step({}));
  if (drive.phase() != trial_phase::stopped || state.crew.focused != station_id::none ||
      state.ship.breaker.condition[0] != fault::fixed || state.ship.breaker.condition[1] != fault::burnt ||
      state.crew.work.kind != work_kind::none)
    error{}("interior verify: braking left focus {}, work {}, relay {}, actor X {:.3f}",
            int(state.crew.focused), int(state.crew.work.kind), int(state.ship.breaker.condition[1]), state.crew.feet.x);

  walk(crew, {-2.62f, .92f});
  open(crew, station_id::breaker, drive.step({}));
  click(crew, layout::modules[2].centre());
  for (uint32_t i = 0; i < extinguish_ticks; ++i) crew.step({}, drive.step({}));
  if (state.ship.breaker.condition[2] != fault::burnt)
    error{}("interior verify: extinguishing failed to make the terminal serviceable");
  click(crew, layout::modules[2].centre(), true);
  crew.step({.leave = true}, drive.step({}));
  if (state.ship.breaker.condition[2] != fault::burnt || state.crew.focused != station_id::none)
    error{}("interior verify: explicit repair cancellation changed the module");
  open(crew, station_id::breaker, drive.step({}));
  for (const int module : {1, 2}) {
    click(crew, layout::modules[size_t(module)].centre(), true);
    for (uint32_t i = 0; i < repair_ticks; ++i) crew.step({}, drive.step({}));
    if (state.ship.breaker.condition[size_t(module)] != fault::fixed)
      error{}("interior verify: retry did not repair module {}", module);
  }
  crew.step({.leave = true}, drive.step({}));
  walk(crew, {-2.62f, -.92f});
  open(crew, station_id::status);
  click(crew, second_row);
  if (state.ship.status.module != 1) error{}("interior verify: status console did not select the module");
  click(crew, {.2f, .1f});
  if (!state.ship.status.faults_only) error{}("interior verify: status console did not change the filter");
  std::cout << "Breaker: completed repairs survived braking, pending work cancelled; fire gate and status passed\n";
}

void verify_grab(const jolt_runtime& physics) {
  cabin room(physics);
  local_crew crew(room, scripts());
  const auto& state = room.state();
  walk(crew, {-2.5f, .67f});
  open(crew, station_id::rail);
  const auto feet = state.crew.feet;
  const float heading = state.crew.heading;
  for (int i = 0; i < 25; ++i)
    crew.step({.turn_delta = .03f}, {.linear_delta_velocity = {-.09f, 0, 0}});
  if (state.crew.focused != station_id::rail || glm::distance(feet, state.crew.feet) > .03f || std::abs(state.crew.heading - heading) < .70f)
    error{}("interior verify: rail grip lost position or blocked looking around");
  crew.step({}, {.linear_delta_velocity = {-.8f, 0, 0}});
  if (state.crew.focused != station_id::none) error{}("interior verify: sharp impact did not release the rail");
  std::cout << "Rail: held the actor during braking, allowed looking, released on impact\n";
}

void verify_auxiliary(const jolt_runtime& physics) {
  cabin room(physics);
  local_crew crew(room, scripts());
  const auto& state = room.state();
  walk(crew, {-.47f, .68f});
  open(crew, station_id::radio);
  click(crew, second_row);
  click(crew, {.5f, .92f});
  if (!state.ship.radio.mark || state.ship.radio.mark->position != preview_contacts()[1].position)
    error{}("interior verify: selected radio signal did not become a navigation mark");

  crew.step({.leave = true});
  walk(crew, {1.58f, .82f});
  open(crew, station_id::optics);
  click(crew, layout::scope.centre());
  click(crew, layout::optic_light.centre());
  if (!state.crew.remote || !state.ship.optics.light[0])
    error{}("interior verify: the periscope light did not respond through the optics screen");
  crew.step({.turn_delta = .9f, .aim_held = true});
  if (state.ship.optics.aim[0].x < .006f || state.ship.optics.aim[0].x > .009f)
    error{}("interior verify: mount turn did not respect its physical speed limit");
  click(crew, layout::optic_back.centre());
  click(crew, layout::turret.centre());
  if (!state.crew.remote || state.ship.optics.periscope || state.ship.optics.light[1])
    error{}("interior verify: turret view did not keep its own lighting control");
  if (glm::length(state.ship.optics.aim[1]) != 0)
    error{}("interior verify: the second optical control inherited the periscope orientation");
  click(crew, layout::optic_back.centre());
  click(crew, layout::scope.centre());
  if (!state.crew.remote || state.ship.optics.aim[0].x < .006f)
    error{}("interior verify: the periscope did not retain its orientation");
  crew.step({.leave = true});
  if (state.crew.remote) error{}("interior verify: leaving the post kept the remote view");

  walk(crew, {2.64f, -.86f});
  open(crew, station_id::locker);
  click(crew, second_row);
  click(crew, take_button);
  if (state.ship.locker.stock[1] != 3 || state.crew.pockets[1] != 1)
    error{}("interior verify: taking a part did not update both inventories");
  click(crew, put_button);
  if (state.ship.locker.stock[1] != 4 || state.crew.pockets[1] != 0)
    error{}("interior verify: returning a part did not update both inventories");
  crew.step({.leave = true});
  open(crew, station_id::captain, {.position = {4, -61, 5}});
  const auto click_panel = [&](const glm::vec2 p) { click(crew, p); };
  click_panel(layout::console().range_buttons[0].centre());
  if (state.ship.sonar.scale != 0 || state.ship.helm.mode != helm_mode::manual)
    error{}("interior verify: changing sonar span changed helm mode or was ignored");
  click_panel(layout::console().range_buttons[1].centre());
  const float range = state.ship.sonar.range();
  click_panel(layout::console().sonar_plan.point({.001f, .5f}));
  if (state.ship.sonar.mark) error{}("interior verify: the covered sonar rim accepted a mark");
  const cabin_motion north{.heading = std::numbers::pi_v<float> * .5f};
  const auto plan_origin = sonar_point(sonar_view::plan, north.position, north, range);
  const auto profile_origin = sonar_point(sonar_view::profile, north.position, north, range);
  // With the bow along world +Z, the cabin camera looks to starboard along world -X.
  const auto relative = sonar_plan_offset(north.position + glm::dvec3(-4, -12, 3), north);
  if (glm::distance(relative, glm::dvec2(3, 4)) > .0001)
    error{}("interior verify: plan readout does not report forward X and starboard Z in metres");
  const auto plan_offset = sonar_point(sonar_view::plan, north.position + glm::dvec3(-4, 0, 4), north, range) - plan_origin;
  const auto profile_offset = sonar_point(sonar_view::profile, north.position + glm::dvec3(0, 4, 4), north, range) - profile_origin;
  for (const float aspect : {4.0f / 3, 16.0f / 9, 21.0f / 9}) {
    const auto scale = layout::captain_view_scale(aspect) * glm::vec2(aspect, 1);
    if (plan_offset.x <= 0 || plan_offset.y >= 0 || profile_offset.x <= 0 || profile_offset.y >= 0 ||
        glm::distance(plan_offset * scale, profile_offset * scale) > .0001f ||
        std::abs(plan_offset.x * scale.x + plan_offset.y * scale.y) > .0001f)
      error{}("interior verify: sonar axes or the one-to-one plot scale are wrong at aspect {:.2f}", aspect);
  }
  click_panel(sonar_point(sonar_view::plan, preview_contacts()[0].position, state.motion, range));
  if (!state.ship.sonar.mark || state.ship.sonar.mark->position != preview_contacts()[0].position ||
      state.ship.helm.mode != helm_mode::manual || state.ship.sonar.target_y != state.motion.position.y)
    error{}("interior verify: clicking the first echo must use the current depth");
  const auto map_click = layout::console().sonar_plan.point({.24f, .55f});
  click_panel(map_click);
  const auto point = state.ship.sonar.mark;
  if (!point || point->name != "POINT" ||
      glm::distance(sonar_point(sonar_view::plan, point->position, state.motion, range), map_click) > .001f)
    error{}("interior verify: plan coordinates do not round-trip");
  const auto course_click = course_point(state, .46f);
  auto press = point_at(crew.hands(), course_click);
  press.primary_held = true;
  crew.step(press, state.motion);
  for (uint32_t i = 1; i < layout::console().course_hold_ticks; ++i)
    crew.step({.primary_held = true}, state.motion);
  if (!captain_course_ready(crew.hands().captain) ||
      std::abs(crew.hands().captain.plan_press->course - .46f) > .001f)
    error{}("interior verify: the held course is unavailable for the preview");
  crew.step({}, state.motion);
  if (crew.hands().captain.plan_press || std::abs(state.ship.helm.course - .46f) > .001f || state.ship.sonar.mark->position != point->position)
    error{}("interior verify: the long click did not change just the course");

  const auto depth_click = layout::console().sonar_profile.point({.72f, .61f});
  const auto depth = sonar_position(sonar_view::profile, depth_click, state.motion, range).y;
  click_panel(depth_click);
  const auto destination = state.ship.sonar.destination();
  click_panel(layout::console().cruise.centre());
  if (state.ship.helm.automatic()) error{}("interior verify: CRUISE bypassed the mode switch");
  click_panel(layout::console().auto_switch.centre());
  if (state.ship.helm.mode != helm_mode::holding || state.ship.helm.target_position != state.motion.position ||
      !destination || state.ship.sonar.destination() != destination)
    error{}("interior verify: AUTO did not capture the boat's position while preserving the selected mark");

  const auto motion_at_grab = state.motion;
  const auto grip = layout::console().depth_track.point({.5f, .54f});
  auto depth_press = point_at(crew.hands(), grip);
  depth_press.primary_held = true;
  crew.step(depth_press, motion_at_grab);
  const auto target_at_grab = state.ship.helm.target_position;
  if (std::abs(target_at_grab.y - sonar_position(sonar_view::profile, grip, motion_at_grab, range).y) > .001 ||
      target_at_grab.x != motion_at_grab.position.x || target_at_grab.z != motion_at_grab.position.z ||
      state.command().vertical_thrust >= 0 || state.ship.sonar.destination() != destination)
    error{}("interior verify: the AUTO depth control did not set only the live depth");
  auto moved = motion_at_grab;
  moved.position.y -= 2;
  crew.step({.primary_held = true}, moved);
  if (state.ship.helm.target_position != target_at_grab)
    error{}("interior verify: a still depth lever moved the world target with the hull");
  const auto deeper = layout::console().depth_track.point({.5f, .72f});
  crew.step({.cursor_delta = deeper - grip, .primary_held = true}, moved);
  if (std::abs(state.ship.helm.target_position.y - sonar_position(sonar_view::profile, deeper, motion_at_grab, range).y) > .001 ||
      state.ship.sonar.destination() != destination)
    error{}("interior verify: dragging the depth lever lost its reference or edited the sonar mark");
  const auto released = layout::console().depth_track.point({.5f, .74f});
  crew.step({.cursor_delta = released - deeper}, motion_at_grab);
  if (crew.hands().captain.dragging != slider::none ||
      std::abs(state.ship.helm.target_position.y - sonar_position(sonar_view::profile, released, motion_at_grab, range).y) > .001)
    error{}("interior verify: releasing the depth lever lost the final cursor movement");
  click_panel(layout::console().cruise.centre());
  if (state.crew.focused != station_id::captain || state.ship.helm.mode != helm_mode::cruising ||
      glm::distance(state.ship.helm.target_position, glm::dvec3(point->position.x, depth, point->position.z)) > .001)
    error{}("interior verify: CRUISE did not combine the plan and profile marks");
  const auto cruise = state.ship.helm.target_position;
  click_panel(grip);
  if (state.ship.helm.mode != helm_mode::cruising || state.ship.helm.target_position.x != cruise.x ||
      state.ship.helm.target_position.z != cruise.z || state.ship.helm.target_position.y == cruise.y ||
      state.ship.sonar.destination() != destination)
    error{}("interior verify: the depth lever interrupted cruise or changed its horizontal route");
  click_panel(layout::console().radio_target.centre());
  click_panel(layout::console().cruise.centre());
  if (state.ship.helm.target_position != preview_contacts()[1].position)
    error{}("interior verify: helm did not accept the radio destination");
  click_panel(layout::console().auto_switch.centre());
  if (state.ship.helm.mode != helm_mode::manual)
    error{}("interior verify: the mode switch did not restore manual control");
  click_panel(layout::console().forward_scope.centre());
  if (!state.crew.remote || !state.ship.optics.periscope || state.crew.focused != station_id::captain)
    error{}("interior verify: captain cannot access the bow periscope in place");
  click_panel(layout::optic_light.centre());
  if (state.ship.optics.light[0]) error{}("interior verify: the captain periscope did not share its light switch");
  crew.step({.optic_back = true}, state.motion);
  if (state.crew.remote || state.crew.focused != station_id::captain)
    error{}("interior verify: the periscope back command left the captain console");
  click_panel(layout::console().sonar_switch.centre());
  if (state.ship.sonar.active) error{}("interior verify: sonar mode switch did not start listening");
  crew.step({.leave = true});
  walk(crew, {1.10f, -.93f});
  walk(crew, {1.10f, 0});
  walk(crew, {-2.75f, 0});
  walk(crew, {-2.75f, -.60f});
  open(crew, station_id::engineering);
  click(crew, power_switch);
  if (state.command().powered)
    error{}("interior verify: engineering did not carry out the engine cut");
  click(crew, power_switch);
  if (!state.command().powered || state.command().thrust != 0)
    error{}("interior verify: engineering restored power with stale thrust");
  std::cout << "Stations: captain sonar, radio mark, locker transfer and both optics passed\n";
}

void verify_sonar_history() {
  sonar_history history;
  cabin_state state;
  state.motion.preview_contacts = false;
  const glm::dvec3 source(12, 4, 6);
  const glm::dvec3 distant(40, 0, 25);
  int rays = 0;
  const auto trace = [&](const glm::vec3) { return std::optional(++rays % 2 == 0 ? distant : source); };
  std::vector<sonar_return> picture;
  history.step(state, trace, source);
  history.visible(state, sonar_view::plan, picture);
  if (rays == 0 || !picture.empty()) error{}("interior verify: active pulse skipped its propagation delay");
  const int initial = rays;
  state.tick = 18;
  history.step(state, trace, source);
  history.visible(state, sonar_view::plan, picture);
  if (picture.empty() || rays != initial || history.wave_radius(state) <= 0)
    error{}("interior verify: active pulse did not leave returns on the sonar");
  const auto observed = picture.front().uv;
  state.motion.position.x += .25;
  state.motion.heading += .01f;
  history.visible(state, sonar_view::plan, picture);
  if (picture.front().uv != observed) error{}("interior verify: old echoes followed sub-step boat motion");
  float radius = history.wave_radius(state);
  for (state.tick = 19; state.tick <= 25; ++state.tick) {
    state.ship.sonar.active = state.tick % 2 == 0;
    history.step(state, trace, source);
    const float expanded = history.wave_radius(state);
    if (rays != initial || expanded <= radius)
      error{}("interior verify: rapid mode switching restarted or cancelled a sonar pulse");
    radius = expanded;
  }
  history.visible(state, sonar_view::profile, picture);
  if (picture.size() != size_t(initial / 4 + 3) || !picture.back().passive)
    error{}("interior verify: passive listening lost the fading echoes or drew a new ping");
  state.tick = 36;
  history.step(state, trace, source);
  history.visible(state, sonar_view::profile, picture);
  if (rays != initial || history.wave_radius(state) < .99f || picture.size() != size_t(initial / 2 + 3))
    error{}("interior verify: a pulse stopped before the distant returns reached the passive screen");
  state.tick += 250;
  history.step(state, trace, source);
  history.visible(state, sonar_view::profile, picture);
  if (rays != initial || picture.size() != 3 || !picture.front().passive)
    error{}("interior verify: stale echoes outlived the phosphor persistence");
  state.ship.sonar.active = true;
  history.step(state, trace, source);
  if (rays != initial * 2 || history.wave_radius(state) != 0)
    error{}("interior verify: returning to active sonar did not ping immediately");
}

void verify_destination() {
  drive_mock drive;
  ship_state ship;
  auto& captain = ship.helm;
  auto motion = drive.step({});
  auto moving = motion;
  moving.forward_speed = 3;
  moving.vertical_speed = -1;
  toggle_auto(captain, moving);
  const auto braking = steer(ship, moving);
  if (captain.target_position != moving.position || braking.thrust >= 0 || braking.vertical_thrust <= 0 || braking.coast)
    error{}("interior verify: engaging AUTO did not immediately counter the current velocity");
  const auto target = motion.position + glm::dvec3(5.6, -1.5, 3.1);
  cruise_to(captain, target, motion);
  for (int ticks = 0; ticks < 1600 && captain.mode == helm_mode::cruising; ++ticks) {
    motion = drive.step(steer(ship, motion));
    arrive(captain, motion);
  }
  if (captain.mode != helm_mode::holding || glm::distance(target, motion.position) >= .19f)
    error{}("interior verify: preview arrived {:.3f} m from its marked destination", glm::distance(target, motion.position));
  std::cout << "Cruise: arrived at a three-coordinate mark and switched to position hold\n";
}

void verify_stations(const jolt_runtime& physics) {
  verify_captain(physics);
  verify_hold();
  verify_repairs(physics);
  verify_grab(physics);
  verify_auxiliary(physics);
  verify_sonar_history();
  verify_destination();
}

void verify_contacts(const jolt_runtime& physics) {
  cabin room(physics);
  local_crew crew(room, scripts());
  const auto& state = room.state();
  for (int i = 0; i < 110; ++i) crew.step({.right = -1});
  if (!state.crew.grounded || state.crew.feet.z < -1.07f || state.crew.feet.z > -.95f)
    error{}("interior verify: passage side collision stopped the actor at Z={:.2f}", state.crew.feet.z);
  walk(crew, {-4.0f, 0});
  const auto crate_x = state.cargo_centre.x;
  for (int i = 0; i < 380; ++i) crew.step({.forward = 1});
  if (state.cargo_centre.x < crate_x + 1.5f || state.cargo_centre.x > 3.02f || state.crew.feet.x > 2.80f ||
      state.cargo_centre.y < .32f) {
    error{}("interior verify: actor/cargo/console contact ended at actor X {:.2f}, cargo ({:.2f}, {:.2f}, {:.2f})",
            state.crew.feet.x, state.cargo_centre.x, state.cargo_centre.y, state.cargo_centre.z);
  }
  std::cout << std::format("Contacts: passage blocked the actor and the console stopped cargo at X={:.2f} m\n",
                           state.cargo_centre.x);
}

void verify_braking(const jolt_runtime& physics) {
  cabin room(physics);
  local_crew crew(room, scripts());
  const auto& state = room.state();
  for (int i = 0; i < 90; ++i) crew.step({});
  const auto at_rest = state.cargo_centre;
  drive_mock drive;
  drive.start_brake_trial();
  for (int i = 0; i < 240 && drive.phase() != trial_phase::steady; ++i) crew.step({}, drive.step({}));
  if (drive.phase() != trial_phase::steady || std::abs(state.motion.forward_speed - 4.0f) > .001f)
    error{}("interior verify: brake trial did not achieve 4 m/s");
  const auto before_steady = state.cargo_centre;
  const auto actor_before = state.crew.feet;
  for (int i = 0; i < 119; ++i) crew.step({}, drive.step({}));
  const float steady_shift = glm::distance(before_steady, state.cargo_centre);
  if (glm::distance(at_rest, before_steady) > .035f || steady_shift > .025f ||
      glm::distance(actor_before, state.crew.feet) > .03f)
    error{}("interior verify: cargo or actor drifted during acceleration or steady motion ({:.3f} m cruise)",
            steady_shift);
  for (int i = 0; i < 170; ++i) crew.step({}, drive.step({}));
  const float cargo_shift = state.cargo_centre.x - before_steady.x;
  const float actor_shift = state.crew.feet.x - actor_before.x;
  if (drive.phase() != trial_phase::stopped || cargo_shift < .22f || actor_shift < .20f ||
      glm::length(state.cargo_velocity) > .12f || !state.crew.grounded || state.cargo_centre.y < .32f)
    error{}("interior verify: brake ended at phase {}, cargo shift {:.3f} m, actor shift {:.3f} m, cargo speed {:.3f}",
            phase_label(drive.phase()), cargo_shift, actor_shift, glm::length(state.cargo_velocity));
  std::cout << std::format("Braking: cruise drift {:.3f} m, cargo travelled {:.2f} m, actor travelled {:.2f} m\n",
                           steady_shift, cargo_shift, actor_shift);
}

}
}

int main() {
  try {
    submarine_coop::interior::scripts();
    const submarine_coop::jolt_runtime physics;
    submarine_coop::interior::verify_stations(physics);
    submarine_coop::interior::verify_contacts(physics);
    submarine_coop::interior::verify_braking(physics);
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
