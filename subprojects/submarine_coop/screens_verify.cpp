// Lua screens without Vulkan. The input of the radio, status, locker and engineering posts is compared on a grid of
// cursor positions with the C++ console these scripts replaced (frozen below as it was on 2026-12-05). The host's
// guarantees are checked with small scripts: the closed vocabulary of a post, argument checks, the command budget,
// setpoint folding, the operator table's lifetime, the instruction budget and script errors.

#include "cabin_resources.h"

#include <algorithm>
#include <array>
#include <format>
#include <functional>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

#include "devils_engine/utils/error.h"

namespace submarine_coop::interior {
namespace {

using devils_engine::utils::error;

// The C++ console of these posts before the scripts.
struct frozen_rect {
  float x, y, w, h;
  bool contains(const glm::vec2 p) const { return p.x >= x && p.x <= x + w && p.y >= y && p.y <= y + h; }
};
constexpr std::array<frozen_rect, 3> rows{{{.07f, .27f, .86f, .17f}, {.07f, .47f, .86f, .17f}, {.07f, .67f, .86f, .17f}}};
constexpr frozen_rect take{.58f, .74f, .31f, .17f};
constexpr frozen_rect return_item{.11f, .74f, .31f, .17f};
constexpr frozen_rect engine_switch{.10f, .68f, .80f, .22f};

int row_at(const glm::vec2 p) {
  for (size_t i = 0; i < rows.size(); ++i) {
    if (rows[i].contains(p)) return int(i);
  }
  return -1;
}

std::vector<command> frozen_console(const station_id at, const glm::vec2 cursor, const bool primary) {
  std::vector<command> out;
  const auto send = [&](const verb what, const int32_t index = 0) { out.push_back({at, what, index, glm::dvec3(0)}); };
  if (!primary) return out;
  switch (at) {
    case station_id::engineering:
      if (engine_switch.contains(cursor)) send(verb::toggle_power);
      break;
    case station_id::status:
      if (cursor.y < .22f) send(verb::status_filter);
      if (const int row = row_at(cursor); row >= 0) send(verb::status_select, row);
      break;
    case station_id::radio:
      if (const int row = row_at(cursor); row >= 0) send(verb::radio_select, row);
      if (cursor.y > .86f) send(verb::radio_send);
      break;
    case station_id::locker:
      if (const int row = row_at(cursor); row >= 0 && row < 2) send(verb::locker_select, row);
      if (take.contains(cursor)) send(verb::locker_take);
      if (return_item.contains(cursor)) send(verb::locker_put);
      break;
    default: break;
  }
  return out;
}

bool same(const std::vector<command>& a, const std::vector<command>& b) {
  return std::ranges::equal(a, b, [](const command& x, const command& y) {
    return x.station == y.station && x.what == y.what && x.index == y.index && x.value == y.value;
  });
}

std::string describe(const std::vector<command>& list) {
  std::string text;
  for (const auto& order : list) text += std::format(" {}[{}]", schema_of(order.what).name, order.index);
  return text.empty() ? " nothing" : text;
}

void verify_against_console(screen_scripts& scripts) {
  cabin_state state;
  size_t compared = 0;
  size_t commanding = 0;
  for (const auto post : {station_id::status, station_id::radio, station_id::locker, station_id::engineering}) {
    state.crew.focused = post;
    scripts.observe(post);
    for (const bool faults_only : {false, true}) {
      state.ship.status.faults_only = faults_only;
      // 1/97 steps never land on a layout edge, where float and double bounds may round apart.
      for (int i = 0; i < 97; ++i) {
        for (int j = 0; j < 97; ++j) {
          const glm::vec2 cursor{.007f + .986f * (float(i) + .5f) / 97, .007f + .986f * (float(j) + .5f) / 97};
          for (const bool primary : {false, true}) {
            std::vector<command> lua;
            scripts.input(post, {.cursor = cursor, .primary = primary, .primary_held = primary, .dt = tick_seconds}, state, lua);
            const auto expected = frozen_console(post, cursor, primary);
            if (!same(lua, expected))
              error{}("screens verify: {} at ({:.4f}, {:.4f}) primary {}: script sent{}, console sent{}", station_name(post),
                      cursor.x, cursor.y, primary, describe(lua), describe(expected));
            ++compared;
            commanding += !expected.empty();
          }
        }
      }
    }
  }
  scripts.observe(station_id::none);
  std::cout << std::format("Console: {} inputs on four posts match the former C++ console, {} of them sent commands\n",
                           compared, commanding);
}

screen_settings settings(const uint64_t instructions = 200000) {
  return {.kit = "screens/kit", .instructions_per_call = instructions, .commands_per_input = 4};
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

const screen_source empty_kit{station_id::none, "inline/kit.lua", "kit = {}"};

void verify_vocabulary() {
  for (size_t i = 0; i <= size_t(verb::dock_toggle); ++i) {
    const auto what = verb(i);
    if (verb_by_name(schema_of(what).name) != what) error{}("screens verify: verb {} has a broken name table", i);
  }
  // Everything a script may try in one input, with the results it reports into its operator table.
  const auto probe = inline_script(station_id::radio, R"(
    function draw(ui) end
    function input(event, view, operator, cmd)
      operator.results = {}
      local function try(...) local ok, reason = cmd:send(...); table.insert(operator.results, ok and "ok" or reason) end
      try("radio_select", 2)         -- ok
      try("radio_select", 4)         -- outside 1..3
      try("radio_select", 1.5)       -- not an index
      try("radio_select")            -- missing argument
      try("toggle_power")            -- another post's verb
      try("self_destruct")           -- unknown
      try("radio_send", 1)           -- extra argument
      try("radio_send")              -- ok
      try("radio_send")              -- ok
      try("radio_send")              -- ok: four of four
      try("radio_send")              -- budget
      last = operator.results
    end
  )");
  // Setpoints fold: a lever dragged many times in one input is one command.
  const auto lever = inline_script(station_id::captain, R"(
    function draw(ui) end
    function input(event, view, operator, cmd)
      for i = 1, 50 do cmd:send("set_thrust", i / 100) end
      operator.calls = (operator.calls or 0) + 1
      cmd:send("sonar_scale", operator.calls)
      cmd:send("set_thrust", 1.5)
    end
  )");
  const std::array screens{probe, lever};
  screen_scripts scripts(settings(), empty_kit, screens);
  cabin_state state;
  state.crew.focused = station_id::radio;
  scripts.observe(station_id::radio);
  std::vector<command> out;
  scripts.input(station_id::radio, {}, state, out);
  if (out.size() != 4 || out[0].what != verb::radio_select || out[0].index != 1 || out[3].what != verb::radio_send)
    error{}("screens verify: the probe sent{} instead of radio_select[1] and three radio_send", describe(out));
  if (scripts.refusals() != 7) error{}("screens verify: {} refusals instead of 7", scripts.refusals());

  out.clear();
  state.crew.focused = station_id::captain;
  scripts.observe(station_id::captain);
  scripts.input(station_id::captain, {}, state, out);
  scripts.input(station_id::captain, {}, state, out);
  // The operator table counts inputs while the focus lasts; a new focus starts a fresh one.
  scripts.observe(station_id::none);
  scripts.observe(station_id::captain);
  scripts.input(station_id::captain, {}, state, out);
  const auto lever_at = [&](const size_t i, const int32_t calls) {
    return out[i].what == verb::set_thrust && out[i].value.x == .5 && out[i + 1].what == verb::sonar_scale &&
           out[i + 1].index == calls - 1;
  };
  if (out.size() != 6 || !lever_at(0, 1) || !lever_at(2, 2) || !lever_at(4, 1))
    error{}("screens verify: lever inputs sent{} instead of set_thrust 0.5 with sonar_scale 0, 1, then 0", describe(out));
  if (scripts.refusals() != 10) error{}("screens verify: {} refusals instead of 10 after three levers past 1", scripts.refusals());
  std::cout << "Vocabulary: closed verbs, post rights, arguments, budget of four, lever folding and operator tables hold\n";

  const auto text = critical_message([&] { scripts.input(station_id::radio, {}, state, out); });
  expect_contains(text, "input without the operator's focus", "input at an unfocused post");
}

void verify_failures() {
  const auto spin = inline_script(station_id::status, "function draw(ui) while true do end end");
  const auto broken = inline_script(station_id::radio, "function draw(ui, view) return view.nothing.at_all end");
  const auto keeper = inline_script(station_id::locker, R"(
    function draw(ui) kept = ui end
    function input(event, view, operator, cmd) kept:fill(0, 0, 1, 1, 0xffffff) end
  )");
  const std::array screens{spin, broken, keeper};
  screen_scripts scripts(settings(5000), empty_kit, screens);
  struct null_painter final : screen_painter {
    glm::vec2 size() const override { return {320, 240}; }
    void fill(float, float, float, float, uint32_t, float) override {}
    void line(float, float, float, float, uint32_t, float) override {}
    void disc(float, float, float, uint32_t) override {}
    void text(float, float, float, float, std::string_view, int, uint32_t, align, float) override {}
  } painter;
  cabin_state state;
  expect_contains(critical_message([&] { scripts.draw(station_id::status, painter, state); }),
                  "draw exceeded the budget of 5000 instructions", "an endless draw");
  expect_contains(critical_message([&] { scripts.draw(station_id::radio, painter, state); }),
                  "inline/radio.lua", "a script error");
  scripts.draw(station_id::locker, painter, state);
  state.crew.focused = station_id::locker;
  scripts.observe(station_id::locker);
  std::vector<command> out;
  expect_contains(critical_message([&] { scripts.input(station_id::locker, {}, state, out); }), "ui is used outside draw",
                  "a kept ui");
  expect_contains(critical_message([] {
                    const std::array none{inline_script(station_id::radio, "function input() end")};
                    screen_scripts host(settings(), empty_kit, none);
                  }),
                  "defines no draw function", "a script without draw");
  std::cout << "Failures: instruction budget, script error, ui kept after draw and missing draw stop with the post named\n";
}

// The shipped screens draw in every state they can show without a script error and stay inside the canvas.
void verify_drawing(screen_scripts& scripts) {
  struct recording_painter final : screen_painter {
    size_t primitives = 0;
    size_t outside = 0;
    void note(const float x, const float y, const float w = 0, const float h = 0) {
      ++primitives;
      outside += x < -.01f || y < -.01f || x + w > 1.01f || y + h > 1.01f;
    }
    glm::vec2 size() const override { return {480, 240}; }
    void fill(const float x, const float y, const float w, const float h, uint32_t, float) override { note(x, y, w, h); }
    void line(const float x1, const float y1, const float x2, const float y2, uint32_t, float) override {
      note(x1, y1);
      note(x2, y2);
    }
    void disc(const float x, const float y, float, uint32_t) override { note(x, y); }
    void text(const float x, const float y, const float w, const float h, std::string_view, int, uint32_t, align, float) override {
      note(x, y, w, h);
    }
  };
  size_t frames = 0;
  for (const auto& face : stations()) {
    if (!scripts.has(face.id)) continue;
    for (int variant = 0; variant < 8; ++variant) {
      cabin_state state;
      state.ship.status.faults_only = variant & 1;
      if (variant & 2) state.ship.breaker.condition.fill(fault::fixed);
      state.ship.power.engines = !(variant & 4);
      state.motion.preview_contacts = !(variant & 4);
      state.ship.status.module = variant % 3 - 1;
      state.ship.locker.slot = size_t(variant % 2);
      state.crew.focused = variant & 1 ? face.id : station_id::none;
      scripts.observe(state.crew.focused);
      recording_painter painter;
      scripts.draw(face.id, painter, state);
      if (painter.primitives == 0 || painter.outside != 0)
        error{}("screens verify: {} variant {} drew {} primitives, {} outside the canvas", station_name(face.id), variant,
                painter.primitives, painter.outside);
      ++frames;
    }
  }
  scripts.observe(station_id::none);
  std::cout << std::format("Drawing: {} frames of the shipped screens in focus and for passers-by\n", frames);
}

} // namespace
} // namespace submarine_coop::interior

int main() {
  try {
    using namespace submarine_coop::interior;
    const auto scripts = load_cabin(SUBMARINE_CABIN_RESOURCES);
    verify_against_console(*scripts);
    verify_drawing(*scripts);
    verify_vocabulary();
    verify_failures();
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
