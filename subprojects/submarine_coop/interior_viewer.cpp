#include "interior_demo.h"
#include "interior_scene.h"
#include "interior_screens.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <format>
#include <iostream>
#include <vector>

#include "devils_engine/input/core.h"
#include "devils_engine/input/events.h"
#include "devils_engine/painter/image_file.h"
#include "devils_engine/playground/cli.h"
#include "devils_engine/playground/frame_pacer.h"
#include "devils_engine/playground/render_resources.h"
#include "devils_engine/utils/error.h"
#include "primitive_view.h"
#include "sonar.h"

namespace submarine_coop::interior {
namespace {

namespace input = devils_engine::input;
namespace pg = devils_engine::playground;
namespace pv = devils_engine::phy03::primitive_view;
using devils_engine::utils::error;

std::string_view fault_label(const fault condition) {
  switch (condition) {
    case fault::arcing: return "ARC";
    case fault::burnt: return "BURNT";
    case fault::burning: return "FIRE";
    case fault::fixed: return "OK";
  }
  return "";
}

std::string_view helm_label(const helm_mode mode) {
  if (mode == helm_mode::holding) return "HOLD";
  if (mode == helm_mode::cruising) return "CRUISE";
  return "MANUAL";
}

enum class action : size_t { forward, back, left, right, use, brake, overview, reset, exit, primary, repair };

struct binding {
  std::string_view action_name;
  std::string_view key_name;
};

constexpr std::array bindings{
  binding{"walk_forward", "key_w"}, binding{"walk_back", "key_s"}, binding{"walk_left", "key_a"},
  binding{"walk_right", "key_d"}, binding{"panel_use", "key_e"}, binding{"brake_test", "key_b"},
  binding{"overview", "tab"}, binding{"reset", "key_r"}, binding{"exit", "escape"}};

void key_callback(GLFWwindow*, int, const int scancode, const int event, int) noexcept {
  input::events::update_key(scancode, event);
}

void mouse_callback(GLFWwindow*, const int button, const int event, int) noexcept {
  input::events::update_mouse_button(button, event);
}

void input_error(const int code, const char* description) noexcept {
  std::fprintf(stderr, "submarine_coop interior input %d: %s\n", code, description);
}

class controls {
public:
  explicit controls(GLFWwindow* window) {
    input::events::init();
    input::events::clear_bindings();
    for (const auto& [name, key_name] : bindings) {
      const auto [key, scancode] = input::key_from_canonical(key_name);
      if (key < 0 || scancode < 0) error{}("submarine_coop interior: cannot bind '{}' to '{}'", name, key_name);
      input::events::set_key(name, scancode, key);
    }
    input::events::set_mouse_button("panel_click", 0);
    input::events::set_mouse_button("repair", 1);
    input::set_window_callback(window, &key_callback);
    input::set_window_callback(window, &mouse_callback);
    input::set_cursor_input_mode(window, DEVILS_ENGINE_INPUT_CURSOR_DISABLED);
    input::set_raw_mouse_motion(window);
    const auto [x, y] = input::cursor_pos(window);
    mouse_x_ = x;
    mouse_y_ = y;
  }

  bool down(const action a) const {
    if (a == action::primary) return input::events::is_pressed("panel_click");
    if (a == action::repair) return input::events::is_pressed("repair");
    return input::events::is_pressed(bindings[size_t(a)].action_name);
  }

  bool once(const action a) {
    const bool pressed = down(a);
    const bool first = pressed && !previous_[size_t(a)];
    previous_[size_t(a)] = pressed;
    return first;
  }

  actor_input read(GLFWwindow* window, const bool overview, const cabin_state& state, const float aspect,
                   const bool escape) {
    const auto [x, y] = input::cursor_pos(window);
    const glm::vec2 delta{float(x - mouse_x_), float(y - mouse_y_)};
    mouse_x_ = x;
    mouse_y_ = y;
    const bool pressed = once(action::use);
    const bool primary = once(action::primary);
    const bool repair = once(action::repair);
    const bool back = down(action::back);
    const bool step_back = once(action::back);
    const bool leave = state.crew.focused != station_id::none &&
                      (step_back || escape || (state.crew.focused == station_id::rail && pressed));
    if (overview) return {};
    return {.forward = float(down(action::forward)) - float(back),
            .right = float(down(action::right)) - float(down(action::left)),
            .turn_delta = delta.x * .0024f, .pitch_delta = -delta.y * .0024f, .use = pressed,
            .leave = leave && !state.crew.remote,
            .cursor_delta = state.crew.focused == station_id::captain && !state.crew.remote
              ? layout::captain_cursor_delta(delta, aspect) : delta * .0028f, .primary = primary,
            .primary_held = down(action::primary), .repair = repair, .aim_held = down(action::repair),
            .optic_back = leave && state.crew.remote};
  }

private:
  std::array<bool, size_t(action::repair) + 1> previous_{};
  double mouse_x_ = 0, mouse_y_ = 0;
};

struct run_options {
  uint32_t frames = 0;
  bool validation = false;
  std::string replay;
  uint32_t sonar_hz = default_sonar_hz;
  // Captured after the last frame; the simulation and the camera stand still until the copy arrives.
  std::string screenshot;
  // One simulation tick per frame instead of wall-clock time, so a frame number names the same state every run.
  bool fixed_step = false;
};

int run(const run_options& options) {
  const auto frames = options.frames;
  const bool validation = options.validation;
  const std::string_view replay_mode = options.replay;
  const auto sonar_hz = options.sonar_hz;
  input::init input_runtime(&input_error);
  std::unique_ptr<GLFWwindow, decltype(&input::destroy)> window(
      input::create_window(1200, 740, "Submarine | interior"), &input::destroy);
  if (!window) error{}("submarine_coop interior: could not create a window");
  controls keyboard(window.get());
  pg::render_resources resources({SUBMARINE_INTERIOR_RESOURCES, SUBMARINE_DECK_RESOURCES,
                                  PHY03_ROOM_RESOURCES, PLAYGROUND_COMMON_RESOURCES});
  pv::renderer renderer(window.get(), "Submarine interior", validation, resources, "submarine_interior");
  cabin_screens screens(resources, renderer.graphics(), renderer.assets(), sonar_hz);
  const jolt_runtime physics;
  auto room = std::make_unique<cabin>(physics);
  local_crew crew(*room);
  drive_mock drive;
  sonar_history sonar;
  panel_replay replay;
  repair_replay repair;
  optic_replay optic;
  const bool auto_panel = replay_mode == "panel";
  const bool auto_repair = replay_mode == "repair";
  const bool auto_optic = replay_mode == "optics";
  bool overview = replay_mode == "brake";
  if (overview) drive.start_brake_trial();
  cabin_mesh mesh;
  station_camera camera;
  pg::frame_pacer pacer(60);
  auto previous = std::chrono::steady_clock::now();
  double accumulator = 0;
  actor_input pending;
  uint32_t drawn = 0;
  bool capture_requested = false;
  while (!input::should_close(window.get())) {
    input::poll_events();
    const auto now = std::chrono::steady_clock::now();
    const double measured = std::clamp(std::chrono::duration<double>(now - previous).count(), 0.0, .10);
    const double dt = capture_requested ? 0.0 : options.fixed_step ? tick_seconds : measured;
    previous = now;
    input::events::update(size_t(dt * 1'000'000));
    const bool escape = keyboard.once(action::exit);
    if (escape && room->state().crew.focused == station_id::none) break;
    if (keyboard.once(action::overview)) {
      overview = !overview;
      pending = {};
      pending.leave = true;
    }
    if (keyboard.once(action::reset)) {
      room = std::make_unique<cabin>(physics);
      crew.reset(*room);
      drive = {};
      sonar = {};
      replay = {};
      repair = {};
      optic = {};
      pending = {};
    }
    if (keyboard.once(action::brake)) drive.start_brake_trial();
    const auto [width, height] = input::framebuffer_size(window.get());
    const float aspect = float(std::max(1u, width)) / float(std::max(1u, height));
    const auto frame = keyboard.read(window.get(), overview, room->state(), aspect, escape);
    pending.forward = frame.forward;
    pending.right = frame.right;
    pending.turn_delta += frame.turn_delta;
    pending.pitch_delta += frame.pitch_delta;
    pending.use |= frame.use;
    pending.leave |= frame.leave;
    pending.cursor_delta += frame.cursor_delta;
    pending.primary |= frame.primary;
    pending.primary_held = frame.primary_held;
    pending.repair |= frame.repair;
    pending.aim_held = frame.aim_held;
    pending.optic_back |= frame.optic_back;

    accumulator += dt;
    while (accumulator >= tick_seconds) {
      const auto motion = drive.step(room->state().command());
      auto current = pending;
      if (auto_panel) current = replay.next(room->state(), crew.hands());
      if (auto_repair) current = repair.next(room->state(), crew.hands());
      if (auto_optic) current = optic.next(room->state(), crew.hands());
      crew.step(current, motion);
      sonar.step(room->state());
      pending = {.forward = frame.forward, .right = frame.right, .primary_held = frame.primary_held,
                 .aim_held = frame.aim_held};
      accumulator -= tick_seconds;
    }

    const auto& state = room->state();
    const auto view = camera.view(state, overview, float(dt), aspect);
    const auto& data = mesh.update(state, crew.hands(), overview);
    if (renderer.draw(view, width, height, data, uint32_t(data.size()), [&](auto& graphics) {
      const auto glass = state.crew.remote ? optic_glass(remote_view(state.ship.optics)) : surface{};
      screens.upload(graphics, state, crew.hands(), camera.eye(overview), overview, glass, width, height, sonar);
    })) {
      if (drawn % 15 == 0) {
        const auto prompt = state.crew.focused != station_id::none ? std::format("{} | Esc / S leave", station_label(state.crew.focused))
          : state.crew.aimed_at != station_id::none && !overview ? std::format("E {}", station_label(state.crew.aimed_at))
          : "WASD Mouse | B brake | Tab deck | R reset";
        input::set_window_title(window.get(), std::format("Submarine | {} | {} | {:.1f} m/s",
          prompt, phase_label(drive.phase()), state.motion.forward_speed));
      }
      if (capture_requested) {
        if (auto frame = renderer.take_capture()) {
          const auto saved = devils_engine::painter::write_image_file(
            options.screenshot, {frame->width, frame->height, frame->bgra, frame->pixels});
          if (!saved) error{}("submarine_coop interior: screenshot '{}': {}", options.screenshot, saved.error());
          std::cout << std::format("submarine_coop interior: wrote {}x{} screenshot to '{}'\n", frame->width,
                                   frame->height, options.screenshot);
          break;
        }
      } else if (++drawn == frames) {
        if (options.screenshot.empty()) break;
        if (!renderer.request_capture()) error{}("submarine_coop interior: the render graph cannot capture a frame");
        capture_requested = true;
      }
    }
    pacer.wait();
  }
  const auto& state = room->state();
  std::cout << std::format("submarine_coop interior: {} frames, {} ticks, helm {} at {:.0f}%, {:.2f} m/s, "
                           "{} | breaker {} / {} / {} | optics {}, light {} | actor X {:.2f} m, cargo X {:.2f} m\n",
        drawn, state.tick, helm_label(state.ship.helm.mode), state.ship.helm.thrust * 100, state.motion.forward_speed,
        phase_label(drive.phase()), fault_label(state.ship.breaker.condition[0]), fault_label(state.ship.breaker.condition[1]),
        fault_label(state.ship.breaker.condition[2]),
        state.crew.remote ? (state.ship.optics.periscope ? "periscope" : "turret") : "stowed",
        state.ship.optics.light[state.ship.optics.device()] ? "on" : "off", state.crew.feet.x, state.cargo_centre.x);
  return 0;
}

}
}

int main(int argc, char** argv) {
  try {
    submarine_coop::interior::run_options options;
    CLI::App app{"Submarine test compartment with a physical actor, cargo and helm"};
    app.add_flag("--validation", options.validation, "Enable Vulkan validation");
    app.add_option("--frames", options.frames, "Frame limit");
    app.add_option("--sonar-hz", options.sonar_hz, "Captain's sonar picture refresh rate")
      ->check(CLI::Range(1u, submarine_coop::interior::max_sonar_hz));
    app.add_option("--replay", options.replay, "Run a helm, repair, braking, or optics demonstration")
      ->check(CLI::IsMember({"panel", "repair", "brake", "optics"}));
    app.add_option("--screenshot", options.screenshot, "Write the frame after --frames to this image (.png, .ppm, .avif)");
    app.add_flag("--fixed-step", options.fixed_step, "Advance one simulation tick per frame");
    if (const auto code = devils_engine::playground::parse_cli(app, argc, argv)) return *code;
    if (!options.screenshot.empty() && options.frames == 0) options.frames = 1;
    return submarine_coop::interior::run(options);
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
