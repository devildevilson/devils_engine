// Lua panels without Vulkan (visage::world_panels with headless fonts). Only what new screens and new content do not
// change is checked: the host's guarantees with small scripts (the closed vocabulary of a post, argument checks, the
// command budget of a draw, setpoint folding, the operator table's lifetime, passers-by without cmd, the instruction
// budget and script errors), the console's press latch against lagging frames, and that every shipped screen draws in
// a spread of states without a script error and inside its window; and the plant's hold on the helm and the optics.

#include "cabin_panels.h"
#include "cabin_resources.h"
#include "interior_demo.h"

#include <filesystem>
#include <format>
#include <functional>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "devils_engine/playground/resource_session.h"
#include "devils_engine/utils/error.h"
#include "devils_engine/visage/header.h"

namespace submarine_coop::interior {
namespace {

using devils_engine::utils::error;

// The fonts of the game's modules, registered without loading: the panels need only their handles to name the
// headless faces, and the scripts request them by the same ids as in the game.
class headless_fonts {
public:
  headless_fonts() : session_(SUBMARINE_DECK_RESOURCES) {
    session_.register_text("fonts", "ttf,otf,woff2,woff");
    session_.parse({SUBMARINE_DECK_RESOURCES, PLAYGROUND_COMMON_RESOURCES});
    for (size_t i = 0; i < cabin_face_ids.size(); ++i) {
      names_[i] = session_.registry().handle(cabin_face_ids[i]);
      if (names_[i].get() == nullptr) error{}("screens verify: font '{}' is missing from the game's modules", cabin_face_ids[i]);
    }
  }
  const std::array<devils_engine::demiurg::resource_handle, cabin_face_count>& names() const { return names_; }

private:
  devils_engine::playground::resource_session session_;
  std::array<devils_engine::demiurg::resource_handle, cabin_face_count> names_;
};

const headless_fonts& fonts() {
  static const headless_fonts instance;
  return instance;
}

std::string describe(const std::vector<command>& list) {
  std::string text;
  for (const auto& order : list) text += std::format(" {}[{}]", schema_of(order.what).name, order.index);
  return text.empty() ? " nothing" : text;
}

// One frame of the operator at post with the pointer at cursor (fractions of the panel).
std::vector<command> operator_frame(cabin_panels& panels, const station_id post, const glm::vec2 cursor, const bool left,
                                    const cabin_state& state) {
  const auto& face = station_surface(post);
  const auto size = panel_size(face);
  panels.begin(post, devils_engine::visage::world_ui_pointer{cursor * size, left, false});
  std::vector<command> out;
  panels.draw(post, size, devils_engine::visage::place_on_surface(face, size), state, true, out);
  return out;
}

// One frame of a passer-by looking at post.
void passer_frame(cabin_panels& panels, const station_id post, const cabin_state& state, const station_id focus = station_id::none) {
  const auto& face = station_surface(post);
  const auto size = panel_size(face);
  panels.begin(focus, std::nullopt);
  std::vector<command> out;
  panels.draw(post, size, devils_engine::visage::place_on_surface(face, size), state, false, out);
  if (!out.empty()) error{}("screens verify: a passer-by at {} sent{}", station_name(post), describe(out));
}

// A press is one command: the button held over the next frames sends nothing more, and a press shorter than a frame
// reaches the panel through the console's latch.
void verify_press_edges(cabin_panels& panels) {
  cabin_state state;
  state.crew.focused = station_id::engineering;
  const glm::vec2 power_switch{.5f, .79f};
  const auto first = operator_frame(panels, station_id::engineering, power_switch, true, state);
  const auto held = operator_frame(panels, station_id::engineering, power_switch, true, state);
  const auto released = operator_frame(panels, station_id::engineering, power_switch, false, state);
  if (first.size() != 1 || !held.empty() || !released.empty())
    error{}("screens verify: press, hold, release sent{} /{} /{} instead of one set_engines", describe(first),
            describe(held), describe(released));
  // A press that starts outside the switch and slides onto it is not a press of the switch.
  operator_frame(panels, station_id::engineering, {.5f, .1f}, true, state);
  const auto slid = operator_frame(panels, station_id::engineering, power_switch, true, state);
  operator_frame(panels, station_id::engineering, power_switch, false, state);
  if (!slid.empty()) error{}("screens verify: a press slid onto the switch sent{}", describe(slid));

  console desk(panels.scripted());
  desk.observe(state);
  std::vector<command> out;
  // Pressed and released within one tick, before any frame.
  desk.handle(point_at(desk.hands(), power_switch), state, out);
  desk.handle({}, state, out);
  draw_operator_frame(panels, desk, state);
  draw_operator_frame(panels, desk, state);
  desk.take_panel_commands(out);
  if (out.size() != 1 || out[0].what != verb::set_engines)
    error{}("screens verify: a press shorter than a frame sent{} instead of one set_engines", describe(out));
  // Two presses in a row with no release between them: the renderer's next frame shows the button up and the
  // press waits for the frame after it.
  out.clear();
  auto held_press = point_at(desk.hands(), power_switch);
  held_press.primary_held = true;
  desk.handle(held_press, state, out);
  draw_operator_frame(panels, desk, state);
  desk.handle(held_press, state, out);
  const auto up = desk.take_pointer();
  if (!up || up->left || !desk.press_pending())
    error{}("screens verify: a second press over a held button did not get a frame with the button up");
  panels.begin(station_id::engineering, std::nullopt);
  draw_operator_frame(panels, desk, state);
  desk.take_panel_commands(out);
  if (out.size() != 2) error{}("screens verify: two presses in a row sent{} instead of two set_engines", describe(out));
  panels.begin(station_id::none, std::nullopt);

  // The renderer's frames lag the ticks: the cursor moves on in a later tick before the frame comes. A press is shown
  // where it was pressed and a release where it was released, else a lever follows the cursor after the release.
  const glm::vec2 pressed_at{.3f, .4f};
  const glm::vec2 released_at{.6f, .45f};
  const glm::vec2 moved_to{.8f, .2f};
  const auto expect = [](console& hands, const glm::vec2 at, const bool left, const std::string_view what) {
    const auto frame = hands.take_pointer();
    if (!frame || frame->left != left || glm::distance(frame->cursor, at) > 1e-6f)
      error{}("screens verify: a lagging frame {}: expected {} at ({:.2f}, {:.2f}), got {}", what, left ? "down" : "up",
              at.x, at.y,
              frame ? std::format("{} at ({:.2f}, {:.2f})", frame->left ? "down" : "up", frame->cursor.x, frame->cursor.y) :
                      std::string("no pointer"));
  };
  console lag(panels.scripted());
  lag.observe(state);
  lag.handle(point_at(lag.hands(), pressed_at), state, out);
  lag.handle({.cursor_delta = moved_to - lag.hands().cursor}, state, out);
  expect(lag, pressed_at, true, "of a click");
  expect(lag, pressed_at, false, "after a click");
  expect(lag, moved_to, false, "after the click's release");
  auto hold = point_at(lag.hands(), pressed_at);
  hold.primary_held = true;
  lag.handle(hold, state, out);
  lag.handle({.cursor_delta = released_at - lag.hands().cursor}, state, out);
  lag.handle({.cursor_delta = moved_to - lag.hands().cursor}, state, out);
  expect(lag, pressed_at, true, "of a held press");
  expect(lag, released_at, false, "after a held press");
  expect(lag, moved_to, false, "after the held press's release");
  std::cout << "Presses: one command per press, none for a hold or a slide, a press between frames is latched, presses in a row each count, lagging frames see presses and releases where the ticks saw them\n";
}

// Inline post scripts with the probe module (verify_resources/screens/probe.lua) to require.
cabin_sources inline_sources(const uint64_t instructions, std::vector<screen_source> screens) {
  return {{.instructions_per_call = instructions, .commands_per_input = 4}, std::move(screens),
          load_screen_modules(SUBMARINE_SCREENS_PROBE_RESOURCES)};
}

screen_source inline_script(const station_id post, std::string text) {
  return {post, std::format("inline/{}.lua", station_name(post)), std::move(text)};
}

std::string critical_message(const std::function<void()>& action) {
  try {
    action();
  } catch (const devils_engine::utils::critical_error& failure) {
    return failure.what();
  }
  error{}("screens verify: the action did not stop with a critical error");
}

void expect_contains(const std::string& text, const std::string_view part, const std::string_view what) {
  if (text.find(part) == std::string::npos) error{}("screens verify: {} reported '{}', expected '{}'", what, text, part);
}

void verify_vocabulary() {
  for (size_t i = 0; i <= size_t(last_verb); ++i) {
    const auto what = verb(i);
    if (verb_by_name(schema_of(what).name) != what) error{}("screens verify: verb {} has a broken name table", i);
  }
  // Everything a script may try in one draw. A passer-by gets neither the operator table nor cmd.
  const auto probe = inline_script(station_id::radio, R"(
    local function draw(view, operator, cmd)
      if operator == nil then
        assert(cmd == nil, "a passer-by got cmd")
        return
      end
      local function try(...) cmd:send(...) end
      try("radio_select", 2)         -- ok
      try("radio_select", 4)         -- outside 1..3
      try("radio_select", 1.5)       -- not an index
      try("radio_select")            -- missing argument
      try("set_engines", true)       -- another post's verb
      try("self_destruct")           -- unknown
      try("radio_send", 1)           -- extra argument
      try("radio_send")              -- ok
      try("radio_send")              -- ok
      try("radio_send")              -- ok: four of four
      try("radio_send")              -- budget
    end
    return draw
  )");
  // Setpoints fold: a lever dragged many times in one draw is one command.
  const auto lever = inline_script(station_id::captain, R"(
    local function draw(view, operator, cmd)
      if operator == nil then return end
      for i = 1, 50 do cmd:send("set_thrust", i / 100) end
      operator.calls = (operator.calls or 0) + 1
      cmd:send("sonar_scale", operator.calls)
      cmd:send("set_thrust", 1.5)
    end
    return { draw = draw }
  )");
  const auto faces = headless_faces();
  cabin_panels panels(faces, fonts().names(), panel_options, inline_sources(200000, {probe, lever}));
  cabin_state state;
  passer_frame(panels, station_id::radio, state);
  auto out = operator_frame(panels, station_id::radio, glm::vec2(.5f), false, state);
  if (out.size() != 4 || out[0].what != verb::radio_select || out[0].index != 1 || out[3].what != verb::radio_send)
    error{}("screens verify: the probe sent{} instead of radio_select[1] and three radio_send", describe(out));
  if (panels.refusals() != 7) error{}("screens verify: {} refusals instead of 7", panels.refusals());

  out.clear();
  const auto lever_frame = [&] {
    const auto sent = operator_frame(panels, station_id::captain, glm::vec2(.5f), false, state);
    out.insert(out.end(), sent.begin(), sent.end());
  };
  lever_frame();
  lever_frame();
  // The operator table counts draws while the focus lasts; a new focus starts a fresh one.
  passer_frame(panels, station_id::captain, state);
  lever_frame();
  const auto lever_at = [&](const size_t i, const int32_t calls) {
    return out[i].what == verb::set_thrust && out[i].value.x == .5 && out[i + 1].what == verb::sonar_scale &&
           out[i + 1].index == calls - 1;
  };
  if (out.size() != 6 || !lever_at(0, 1) || !lever_at(2, 2) || !lever_at(4, 1))
    error{}("screens verify: lever draws sent{} instead of set_thrust 0.5 with sonar_scale 0, 1, then 0", describe(out));
  if (panels.refusals() != 10) error{}("screens verify: {} refusals instead of 10 after three levers past 1", panels.refusals());
  std::cout << "Vocabulary: closed verbs, post rights, arguments, budget of four, lever folding, operator tables and "
               "passers-by without cmd hold\n";

  const auto text = critical_message([&] {
    panels.begin(station_id::captain, std::nullopt);
    std::vector<command> sent;
    const auto size = panel_size(station_surface(station_id::radio));
    panels.draw(station_id::radio, size, devils_engine::visage::place_on_surface(station_surface(station_id::radio), size),
                state, true, sent);
  });
  expect_contains(text, "drawn as focused while the operator is at", "a focused draw at another post");
}

// A critical error ends the host: every case gets a fresh one.
void verify_failures() {
  const auto faces = headless_faces();
  cabin_state state;
  const auto host = [&](screen_source script) {
    return std::make_unique<cabin_panels>(faces, fonts().names(), panel_options, inline_sources(5000, {std::move(script)}));
  };
  const auto status_draw = [&](const std::string_view body) {
    return critical_message([&] {
      passer_frame(*host(inline_script(station_id::status, std::format("local probe = require('screens/probe') return function() {} end",
                                                                       body))),
                   station_id::status, state);
    });
  };
  const auto spin_text = critical_message([&] {
    passer_frame(*host(inline_script(station_id::status, "return function() while true do end end")), station_id::status, state);
  });
  expect_contains(spin_text, "instruction budget exceeded", "an endless draw");
  expect_contains(spin_text, "inline/status.lua", "an endless draw");
  const auto load_spin = critical_message([&] { host(inline_script(station_id::status, "while true do end")); });
  expect_contains(load_spin, "instruction budget exceeded", "an endless top level");
  expect_contains(load_spin, "inline/status.lua", "an endless top level");
  expect_contains(critical_message([&] {
                    passer_frame(*host(inline_script(station_id::radio, "return function(view) return view.nothing.at_all end")),
                                 station_id::radio, state);
                  }),
                  "inline/radio.lua", "a script error");
  const auto keeper = host(inline_script(station_id::locker, R"(
    local function draw(view, operator, cmd)
      if cmd then kept = cmd else kept:send("locker_take") end
    end
    return draw
  )"));
  operator_frame(*keeper, station_id::locker, glm::vec2(.5f), false, state);
  expect_contains(critical_message([&] { passer_frame(*keeper, station_id::locker, state); }),
                  "cmd is used outside the operator's draw", "a kept cmd");
  expect_contains(critical_message([&] { host(inline_script(station_id::radio, "function draw() end")); }),
                  "must return its draw function", "a script that does not return draw");
  // Reading through the read-only wrappers works as with tables; a write at any depth is refused.
  host(inline_script(station_id::status, R"(
    local probe = require('screens/probe')
    local sum = 0
    for i, row in ipairs(probe.rows) do sum = sum + i * row.h end
    local keys = 0
    for key in pairs(probe) do keys = keys + 1 end
    assert(#probe.rows == 2 and sum == 5 and keys == 2 and probe.rows == probe.rows and require('screens/probe') == probe)
    assert(getmetatable(probe) == false and probe.call(1) == 2)
    return function() end
  )"));
  for (const auto& [body, what] : {std::pair{"probe.ink = 0", "a write into a module"},
                                   std::pair{"probe.rows[1].h = 0", "a write into a table of a module"},
                                   std::pair{"nk.button = nil", "a write into nk"},
                                   std::pair{"cabin.degrees = nil", "a write into cabin"},
                                   std::pair{"cabin.layout().thrust.x = 0", "a write into the console layout"},
                                   std::pair{"string.rep = nil", "a write into a library"}})
    expect_contains(status_draw(body), "shared table is read-only", what);
  expect_contains(status_draw("rawset(probe.rows, 1, 0)"), "table expected", "rawset on a table of a module");
  expect_contains(status_draw("setmetatable(probe, nil)"), "table expected", "setmetatable on a module");
  expect_contains(status_draw("for i = 1, 9 do nk.push_font(0, 12) end"), "past the Nuklear font stack", "nine fonts pushed");
  expect_contains(status_draw("panel.pressed('fire')"), "an action the panels do not name", "an action the host did not name");
  // Scripts read the operator's input as actions only: Nuklear's mouse buttons are not in their nk.
  passer_frame(*host(inline_script(station_id::status,
                                   "assert(nk.input == nil and nk.buttons == nil and panel.pressed and panel.down) "
                                   "return function() end")),
               station_id::status, state);
  expect_contains(critical_message([&] { host(inline_script(station_id::radio, "local probe = require('screens/none')")); }),
                  "require('screens/none'): no such resource", "an unknown module");
  std::cout << "Failures: instruction budget in a draw and at the top level, script error, cmd kept after the operator's "
               "draw, a script without returned draw, writes at any depth of a module, nk, cabin and libraries, an "
               "unknown module, an action the host did not name and a font stack overflow stop with the script named; "
               "nk has no mouse buttons\n";
}

// The shipped screens draw in every state they can show without a script error and stay inside their window.
void verify_drawing(cabin_panels& panels) {
  auto& context = panels.panels().batch().context();
  size_t frames = 0;
  for (const auto& face : stations()) {
    if (!panels.has(face.id)) continue;
    const auto size = panel_size(face);
    for (int variant = 0; variant < 8; ++variant) {
      cabin_state state;
      state.ship.status.faults_only = variant & 1;
      if (variant & 2) state.ship.breaker.condition.fill(fault::fixed);
      state.ship.power.engines = !(variant & 4);
      state.ship.power.reactor = variant != 6;
      state.motion.preview_contacts = !(variant & 4);
      state.ship.status.module = variant % 3 - 1;
      state.ship.locker.slot = size_t(variant % 2);
      if (variant & 1) {
        state.crew.focused = face.id;
        operator_frame(panels, face.id, {.5f, .5f}, false, state);
      } else {
        passer_frame(panels, face.id, state);
      }
      size_t primitives = 0;
      size_t texts = 0;
      size_t outside = 0;
      const auto note = [&](const float x, const float y, const float w, const float h) {
        ++primitives;
        outside += x < -1 || y < -1 || x + w > size.x + 1 || y + h > size.y + 1;
      };
      const nk_command* command = nullptr;
      nk_foreach(command, &context) {
        if (command->type == NK_COMMAND_RECT_FILLED) {
          const auto* r = reinterpret_cast<const nk_command_rect_filled*>(command);
          note(r->x, r->y, r->w, r->h);
        } else if (command->type == NK_COMMAND_TEXT) {
          const auto* t = reinterpret_cast<const nk_command_text*>(command);
          note(t->x, t->y, t->w, t->h);
          ++texts;
        }
      }
      if (primitives == 0 || texts == 0 || outside != 0)
        error{}("screens verify: {} variant {} drew {} primitives ({} texts), {} outside the window", station_name(face.id),
                variant, primitives, texts, outside);
      ++frames;
    }
  }
  panels.begin(station_id::none, std::nullopt);
  std::cout << std::format("Drawing: {} frames of the shipped screens in focus and for passers-by\n", frames);
}

// ---- The captain's console.

namespace visage = devils_engine::visage;

std::vector<cabin_state> captain_states() {
  std::vector<cabin_state> states;
  for (int variant = 0; variant < 8; ++variant) {
    cabin_state state;
    state.crew.focused = station_id::captain;
    state.motion.position = {12.5, -61.25, -7.75};
    state.motion.heading = .4f + .7f * float(variant);
    state.motion.forward_speed = 1.25f * float(variant % 3) - .5f;
    auto& ship = state.ship;
    ship.power.engines = variant != 3;
    ship.power.reactor = variant != 2;
    ship.sonar.scale = size_t(variant % 3);
    ship.sonar.active = variant % 2 == 0;
    if (variant >= 4) {
      ship.helm.mode = variant == 5 ? helm_mode::cruising : helm_mode::holding;
      ship.helm.target_position = state.motion.position + glm::dvec3(9, 3.5, -4);
    } else {
      ship.helm.thrust = variant == 1 ? .6f : 0;
      ship.helm.vertical = variant == 2 ? -.4f : 0;
    }
    if (variant % 3 == 1) ship.sonar.mark = navigation_mark{state.motion.position + glm::dvec3(14, 0, 6), "MARK"};
    if (variant % 4 == 2) ship.sonar.target_y = -58.5;
    if (variant == 6) ship.radio.mark = navigation_mark{{40, -60, 2}, "HUB"};
    if (variant >= 6) ship.airlock.docking = dock_panel{variant == 6 ? 3.25 : 0.4, variant == 6 ? dock_status::ready : dock_status::berthed};
    states.push_back(state);
  }
  return states;
}

// The captain's console draws in every state and gesture without a script error and inside its window: on the post
// (720 px) for passers-by and full-screen for the operator, with and without sonar pictures, with a press held on the
// plan past the course time.
void verify_captain_drawing(cabin_panels& panels) {
  const auto& face = station_surface(station_id::captain);
  const auto post_size = panel_size(face, post_panel_height(station_id::captain));
  const glm::vec2 full_size{std::round(613.0f * layout::console().aspect), 613.0f};
  auto& context = panels.panels().batch().context();
  size_t frames = 0;
  size_t primitives = 0;
  const auto check = [&](const glm::vec2 size, const std::string_view what) {
    size_t drawn = 0;
    const nk_command* command = nullptr;
    nk_foreach(command, &context) {
      glm::ivec4 box;
      if (command->type == NK_COMMAND_RECT_FILLED) {
        const auto* r = reinterpret_cast<const nk_command_rect_filled*>(command);
        box = {r->x, r->y, r->w, r->h};
      } else if (command->type == NK_COMMAND_TEXT) {
        const auto* t = reinterpret_cast<const nk_command_text*>(command);
        box = {t->x, t->y, t->w, t->h};
      } else {
        continue;
      }
      if (box.x < -1 || box.y < -1 || box.x + box.z > size.x + 1 || box.y + box.w > size.y + 1)
        error{}("screens verify: captain drawing {}: a primitive at ({}, {}, {}, {}) leaves the {}x{} window", what, box.x,
                box.y, box.z, box.w, size.x, size.y);
      ++drawn;
    }
    if (drawn == 0) error{}("screens verify: captain drawing {}: nothing drawn", what);
    ++frames;
    primitives += drawn;
  };
  for (const bool sonar : {false, true}) {
    panels.set_sonar_ready(sonar);
    for (auto state : captain_states()) {
      for (const auto aimed : {station_id::none, station_id::captain}) {
        state.crew.aimed_at = aimed;
        state.crew.focused = station_id::none;
        panels.begin(station_id::none, std::nullopt);
        std::vector<command> sent;
        panels.draw(station_id::captain, post_size, visage::place_on_surface(face, post_size), state, false, sent);
        check(post_size, std::format("on the post, sonar {}, aimed {}", sonar, station_name(aimed)));
      }
      state.crew.focused = station_id::captain;
      state.crew.aimed_at = station_id::none;
      const auto& console = layout::console();
      const auto operator_frame = [&](const glm::vec2 cursor, const bool held, const std::string_view what) {
        panels.begin(station_id::captain, visage::world_ui_pointer{cursor * full_size, held, false});
        std::vector<command> sent;
        panels.draw(station_id::captain, full_size, visage::place_on_surface(face, full_size), state, true, sent);
        check(full_size, std::format("{}, sonar {}", what, sonar));
        ++state.tick;
      };
      const auto hover = console.sonar_plan.point({.41f, .37f});
      operator_frame(hover, false, "hover on the plan");
      for (uint32_t t = 0; t < console.course_hold_ticks + 2; ++t) operator_frame(hover, true, "held on the plan");
      operator_frame(hover, false, "released on the plan");
      operator_frame(console.thrust.point({.3f, .5f}), false, "off the plan");
    }
  }
  // Every dock status and numbers past the indicators' slots: a value too long for its slots is a script error, a
  // number past the scale shows dashes.
  for (int status = 0; status <= int(dock_status::berthed); ++status) {
    for (const double scale : {1.0, 1000.0}) {
      auto state = captain_states().front();
      state.crew.focused = station_id::none;
      state.motion.position = {-12.34 * scale, -1.234 * scale, 9.87 * scale};
      state.motion.forward_speed = float(-.1234 * scale);
      state.motion.vertical_speed = float(.1234 * scale);
      state.ship.airlock.docking = dock_panel{.357 * scale * scale, dock_status(status)};
      panels.begin(station_id::none, std::nullopt);
      std::vector<command> sent;
      panels.draw(station_id::captain, post_size, visage::place_on_surface(face, post_size), state, false, sent);
      check(post_size, std::format("dock status {}, scale {}", status, scale));
    }
  }
  panels.set_sonar_ready(false);
  panels.begin(station_id::none, std::nullopt);
  std::cout << std::format("Captain drawing: {} frames on the post and full-screen, {} primitives inside the window\n",
                           frames, primitives);
}

// The plant feeds the engines and the optics: off, the helm heaves to and refuses thrust, the optics do not open and their
// light does not come on; on again, the helm takes thrust.
void verify_power_rules() {
  ship_state ship;
  ship_view view{ship.helm, ship.power, ship.sonar, ship.radio, ship.breaker, ship.status, ship.locker, ship.optics,
                 ship.airlock};
  station_id focused = station_id::captain;
  bool remote = false;
  crew_work work;
  std::array<uint8_t, 2> pockets{};
  std::optional<uint8_t> suit;
  crew_view crew{focused, remote, work, pockets, suit, 0};
  cabin_motion motion;
  const command thrust{station_id::captain, verb::set_thrust, 0, {.5, 0, 0}};
  if (apply(view, crew, thrust, motion) != command_result::applied || ship.helm.thrust != .5f)
    error{}("screens verify: the powered helm refused thrust");
  ship.optics.light[0] = true;
  switch_reactor(view, false, motion);
  if (ship.helm.thrust != 0 || ship.optics.light[0] || steer(ship.helm, ship.power, motion).powered)
    error{}("screens verify: the plant went off and the helm kept thrust, the light or power");
  if (apply(view, crew, thrust, motion) != command_result::refused ||
      apply(view, crew, {station_id::captain, verb::optics_open, 0, {}}, motion) != command_result::refused)
    error{}("screens verify: without the plant the helm took thrust or the periscope opened");
  focused = station_id::optics;
  remote = true;
  if (apply(view, crew, {station_id::optics, verb::set_optics_light, 1, {}}, motion) != command_result::refused)
    error{}("screens verify: without the plant the optics' light came on");
  remote = false;
  focused = station_id::captain;
  switch_reactor(view, true, motion);
  if (apply(view, crew, thrust, motion) != command_result::applied)
    error{}("screens verify: the plant came back and the helm still refused thrust");
  std::cout << "Power: without the plant the helm heaves to and refuses thrust, the optics stay shut and dark\n";
}

} // namespace
} // namespace submarine_coop::interior

int main() {
  using namespace submarine_coop::interior;
  const auto faces = headless_faces();
  const auto set = submarine_coop::boat::load_boat(std::filesystem::path(SUBMARINE_BOATS) / "coastal/coastal_boat.tavl");
  cabin_panels panels(faces, fonts().names(), panel_options, load_cabin(SUBMARINE_CABIN_RESOURCES, set));
  verify_press_edges(panels);
  verify_drawing(panels);
  verify_captain_drawing(panels);
  verify_vocabulary();
  verify_failures();
  verify_power_rules();
  return 0;
}
