#include "session_tape.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>
#include <iostream>
#include <numbers>
#include <utility>

#include <glm/ext/matrix_transform.hpp>

#include <tavl/deserialize.h>

#include "devils_engine/input/bindings.h"
#include "devils_engine/input/core.h"
#include "devils_engine/input/events.h"
#include "devils_engine/playground/cli.h"
#include "devils_engine/utils/error.h"
#include "devils_engine/utils/fileio.h"

#include "exterior_view.h"
#include "interior_scene.h"
#include "cabin_resources.h"
#include "interior_screens.h"
#include "runtime.h"

namespace submarine_coop {
namespace {

namespace input = devils_engine::input;
namespace pg = devils_engine::playground;
namespace painter = devils_engine::painter;
using namespace interior;

enum class viewpoint { cabin, deck, chase, optics, outpost };

constexpr float pascals_per_bar = 1e5f;

// The state of a water control under the eye: the pump's switch, the dive lock filling or draining.
std::string control_state(const boat::target item, const water_readout& water, const power_system& power) {
  if (item.kind != boat::target_kind::device) return {};
  if (boat::device(item.index) == boat::device::reactor) return power.reactor ? " (running)" : " (stopped)";
  if (boat::device(item.index) == boat::device::pump) return water.pump ? " (on)" : " (off)";
  if (boat::device(item.index) == boat::device::dive_cycle) return water.fill ? " (filling)" : " (draining)";
  return {};
}

// The actions the voyage reads; resources/input/bindings.tavl binds each of them to its keys.
constexpr std::array voyage_actions{"walk_forward", "walk_back", "walk_left", "walk_right", "crouch", "jump", "use",
                                    "leave", "quit", "click", "repair", "view", "deck"};

// Called by the viewer after the window exists: key names need a live GLFW to resolve.
void bind_input() {
  using devils_engine::utils::error;
  const std::string path = SUBMARINE_INPUT_BINDINGS;
  const auto text = devils_engine::file_io::read_text(path);
  if (!text) error{}("submarine_coop: input layout '{}' cannot be read: {}", path, devils_engine::file_io::describe(text.error()));
  tavl::parser parser;
  parser.add_default_operator();
  parser.flush(*text);
  parser.finish();
  input::bindings_config layout;
  tavl::ct_context context;
  tavl::deserialize(parser, context, layout);
  if (!context.diagnostics.empty()) {
    const auto& first = context.diagnostics.front();
    error{}("submarine_coop: input layout '{}': {} tavl diagnostics, first '{}' at {}:{} field '{}'", path,
            context.diagnostics.size(), tavl::to_string(first.error.type), first.error.span.line, first.error.span.column,
            first.field);
  }
  for (const std::string_view action : voyage_actions) {
    const auto found = layout.actions.find(std::string(action));
    if (found == layout.actions.end() || found->second.empty())
      error{}("submarine_coop: input layout '{}' binds no key to action '{}'", path, action);
  }
  for (const auto& [action, keys] : layout.actions) {
    if (std::ranges::find(voyage_actions, std::string_view(action)) == voyage_actions.end())
      error{}("submarine_coop: input layout '{}' binds '{}', which is not an action of the voyage", path, action);
  }
  if (!input::validate_bindings(layout)) error{}("submarine_coop: input layout '{}' has a key libs/input does not know", path);
  input::apply_bindings(layout);
}

float axis(const std::string_view positive, const std::string_view negative) {
  return float(input::events::is_pressed(positive)) - float(input::events::is_pressed(negative));
}

bool just_pressed(const std::string_view action, bool& latch) {
  const bool down = input::events::is_pressed(action);
  const bool pressed = down && !latch;
  latch = down;
  return pressed;
}

uint32_t rgba(const glm::vec4 colour) {
  const auto rgb = glm::uvec3(glm::clamp(glm::vec3(colour), glm::vec3(0), glm::vec3(1)) * 255.0f + .5f);
  return rgb.r | rgb.g << 8 | rgb.b << 16 | 0xff000000u;
}

class voyage_view {
public:
  // With a recorder each tick goes to the tape; with a replay the ticks come from the tape and the input only moves the
  // cameras that do not belong to the session (the chase camera's orbit).
  voyage_view(voyage& trip, const viewpoint start, const bool fall, session_recorder* recorder, session_replay* replay)
      : trip_(trip), chase_(trip.boat, .56f), view_(start), shown_(start), fall_(fall), recorder_(recorder), replay_(replay) {}

  chunks::controlled_view frame(const pg::camera_motion& input, const float dt, const float aspect) {
    auto result = frame_view(input, dt, aspect);
    if (replay_)
      result.title_suffix = std::format("Replay {} / {}{} | {}", replay_->played(), replay_ticks_,
                                        replay_->divergence() ? " DIVERGED" : "", result.title_suffix);
    return result;
  }

  void set_replay_ticks(const size_t ticks) { replay_ticks_ = ticks; }

private:
  chunks::controlled_view frame_view(const pg::camera_motion& input, const float dt, const float aspect) {
    const bool change_view = just_pressed("view", view_latch_);
    const bool change_deck = just_pressed("deck", deck_latch_);
    const bool quit_pressed = just_pressed("quit", quit_latch_);
    const bool use = just_pressed("use", use_latch_);
    const bool click = just_pressed("click", click_latch_);
    const bool repair = just_pressed("repair", repair_latch_);
    const bool leave = just_pressed("leave", leave_latch_);
    const bool jump = just_pressed("jump", jump_latch_);
    const auto& state = trip_.room.state();
    if (quit_pressed && (replay_ || state.crew.focused == station_id::none)) {
      chunks::controlled_view quit;
      quit.close = true;
      return quit;
    }

    if (replay_) return replay_frame(input, dt, aspect);
    if (!trip_.boat.walker() && (change_view || change_deck)) {
      const auto requested = change_view ? viewpoint::chase : viewpoint::deck;
      view_ = view_ == requested ? viewpoint::cabin : requested;
      pending_ = {.leave = true};
    }
    actor_input buttons;
    if (trip_.boat.walker() || (view_ == viewpoint::cabin && !change_view && !change_deck)) {
      buttons.forward = axis("walk_forward", "walk_back");
      buttons.right = axis("walk_right", "walk_left");
      buttons.crouch = input::events::is_pressed("crouch");
      buttons.rise = input::events::is_pressed("jump");
      pending_.jump |= jump;
      buttons.primary_held = click_latch_;
      buttons.aim_held = repair_latch_;
      pending_.turn_delta += input.look_delta.x * .0024f;
      pending_.pitch_delta -= input.look_delta.y * .0024f;
      pending_.cursor_delta += state.crew.focused == station_id::captain && !state.crew.remote
        ? layout::captain_cursor_delta(input.look_delta, aspect) : input.look_delta * .0028f;
      pending_.use |= use;
      pending_.leave |= state.crew.focused != station_id::none && !state.crew.remote &&
        (leave || (state.crew.focused == station_id::rail && use));
      pending_.optic_back |= state.crew.remote && leave;
      pending_.primary |= click;
      pending_.repair |= repair;
    }
    pending_.forward = buttons.forward;
    pending_.right = buttons.right;
    pending_.crouch = buttons.crouch;
    pending_.rise = buttons.rise;
    pending_.fall |= std::exchange(fall_, false);
    pending_.primary_held = buttons.primary_held;
    pending_.aim_held = buttons.aim_held;

    elapsed_ += dt;
    while (elapsed_ >= tick_seconds) {
      trip_.tick(pending_);
      if (recorder_) recorder_->tick(trip_, pending_, uint8_t(view_));
      pending_ = buttons;
      elapsed_ -= tick_seconds;
    }
    // The viewer moves the streamer to this centre after the frame; the collision window moves with it, once.
    const auto before = trip_.boat.window_centre();
    const auto stream_centre = trip_.boat.move_window();
    if (recorder_ && stream_centre != before) recorder_->window_moved();
    return show(input, dt, aspect, stream_centre);
  }

  // The tape's ticks at the pace of the frames: a tick whose chunks have not arrived waits, and a tick after which the
  // window moved ends the frame's ticks, so that the streamer sees the new centre as it did in the recording.
  chunks::controlled_view replay_frame(const pg::camera_motion& input, const float dt, const float aspect) {
    elapsed_ += dt;
    while (elapsed_ >= tick_seconds) {
      const auto step = replay_->step(trip_);
      if (step == replay_step::waiting || step == replay_step::finished) {
        elapsed_ = std::min(elapsed_, double(tick_seconds));
        break;
      }
      elapsed_ -= tick_seconds;
      view_ = viewpoint(replay_->last()->view);
      if (step == replay_step::window_moved) break;
    }
    return show(input, dt, aspect, trip_.boat.window_centre());
  }

  chunks::controlled_view show(const pg::camera_motion& input, const float dt, const float aspect,
                               const devils_engine::originator::chunk_key stream_centre) {
    const auto& state = trip_.room.state();

    if (const auto& walker = trip_.boat.walker()) {
      shown_ = viewpoint::outpost;
      chunks::controlled_view result;
      result.eye = walker->feet;
      result.eye.position.y += 1.59;
      chunks::rebase(result.eye, chunk_span);
      result.yaw = walker->heading; // The camera also counts yaw from +X towards +Z.
      result.pitch = walker->pitch;
      result.stream_centre = stream_centre;
      result.title_suffix = "Outpost | WASD | Walk back through the dock to board";
      result.draw_overlay = false;
      result.fog_distance = 36.0f;
      result.lamp = 1.0f;
      if (glm::length(trip_.to_cabin(chunks::absolute_position(walker->feet, chunk_span))) < 24.0f)
        append_cabin(result, state, false);
      return result;
    }
    if (view_ == viewpoint::chase) {
      auto result = chase_.frame(input);
      result.stream_centre = stream_centre;
      result.fog_distance = 48.0f;
      result.title_suffix = std::format("Chase | {:.1f} m/s | Tab cabin", glm::length(trip_.boat.hull().linear_velocity));
      return result;
    }

    chunks::controlled_view result;
    const auto& hull = trip_.boat.hull();
    result.stream_centre = stream_centre;
    result.draw_overlay = false;
    glm::vec3 direction;
    if (view_ == viewpoint::cabin && state.crew.remote) {
      shown_ = viewpoint::optics;
      const auto& optics = state.ship.optics;
      const auto pose = remote_view(optics, state.optics);
      eye_ = pose.eye;
      const auto ahead = glm::vec3(-pose.direction.x, pose.direction.y, -pose.direction.z);
      glass_ = optic_glass({eye_, ahead});
      direction = hull.rotation * ahead;
      result.lamp = optics.light[optics.device()] ? 4.0f : 0.0f;
      result.fog_distance = 48.0f;
    } else {
      shown_ = view_;
      const bool deck = view_ == viewpoint::deck;
      camera_.update(state, deck, dt, aspect);
      eye_ = camera_.eye(deck);
      direction = hull.rotation * camera_.direction(deck);
      result.draw_chunks = false;
      append_cabin(result, state, deck);
    }
    result.eye = hull.position;
    result.eye.position += glm::dvec3(hull.rotation * (trip_.cabin_origin() + eye_));
    chunks::rebase(result.eye, chunk_span);
    result.yaw = std::atan2(direction.z, direction.x);
    result.pitch = std::asin(std::clamp(direction.y, -1.0f, 1.0f));
    if (shown_ == viewpoint::deck) result.title_suffix = "Deck | V return";
    else if (state.crew.focused != station_id::none) result.title_suffix = std::format("{} | Esc / S leave", station_label(state.crew.focused));
    else if (state.crew.aimed_at != station_id::none) result.title_suffix = std::format("E {}", station_label(state.crew.aimed_at));
    else if (state.structure_aim)
      result.title_suffix = std::format("E {}{}", trip_.room.structure().layout.name_of(*state.structure_aim),
                                        control_state(*state.structure_aim, state.water, state.ship.power));
    else result.title_suffix = trip_.boat.stats().launched ? "WASD | C crouch | Space jump | Tab chase | V deck"
                                                           : "Preparing world collision";
    // The water where the crew member stands and the pressure at the chest against the worn suit's limit.
    const auto& wet = state.water;
    const auto water_note = wet.disabled ? std::string("OUT OF ACTION: pressure") :
      std::format("{} water {:.2f} m | {:.1f} / {:.1f} bar", wet.room, wet.level, wet.pressure / pascals_per_bar,
                  wet.limit / pascals_per_bar);
    if (shown_ != viewpoint::deck) result.title_suffix = water_note + " | " + result.title_suffix;
    return result;
  }

public:
  void upload(cabin_screens& screens, painter::graphics_base& graphics, const chunks::local_frame& frame,
              const uint32_t width, const uint32_t height) const {
    if (view_ == viewpoint::chase || shown_ == viewpoint::outpost) {
      screens.clear(graphics);
      return;
    }
    const auto& hull = trip_.boat.hull();
    const auto origin = chunks::chunk_offset(hull.position.key, frame.key, chunk_span) +
                        glm::vec3(hull.position.position) + hull.rotation * trip_.cabin_origin();
    const auto transform = glm::translate(glm::mat4(1), origin) * glm::mat4_cast(hull.rotation);
    screens.upload(graphics, trip_.room.state(), trip_.desk, eye_, shown_ == viewpoint::deck, glass_, width, height, trip_.sonar,
                   transform, shown_ != viewpoint::optics);
  }

private:
  static void append_mesh(chunks::controlled_view& result, const vertices& vertices, const glm::dvec3 origin,
                          const glm::quat& orientation) {
    result.triangles.reserve(result.triangles.size() + vertices.size() / 3);
    for (size_t i = 0; i < vertices.size(); i += 3) {
      const auto point = [&](const size_t index) { return origin + glm::dvec3(orientation * glm::vec3(vertices[index].position)); };
      result.triangles.push_back({{point(i), point(i + 1), point(i + 2)}, rgba(vertices[i].color)});
    }
  }

  void append_cabin(chunks::controlled_view& result, const cabin_state& state, const bool deck) {
    append_mesh(result, mesh_.update(state, trip_.room.structure(), trip_.desk.hands(), deck), trip_.to_world(glm::vec3(0)),
                trip_.boat.hull().rotation);
  }

  voyage& trip_;
  chase_camera chase_;
  cabin_mesh mesh_;
  station_camera camera_;
  viewpoint view_ = viewpoint::cabin;
  viewpoint shown_ = viewpoint::cabin;
  double elapsed_ = 0;
  actor_input pending_;
  glm::vec3 eye_{0};
  surface glass_{};
  bool view_latch_ = false, deck_latch_ = false, quit_latch_ = false;
  bool fall_ = false; // --fall: the first tick drops the crew member as the doll.
  bool use_latch_ = false, click_latch_ = false, repair_latch_ = false, leave_latch_ = false, jump_latch_ = false;
  session_recorder* recorder_ = nullptr;
  session_replay* replay_ = nullptr;
  size_t replay_ticks_ = 0;
};

}
}

int main(int argc, char** argv) {
  namespace pg = devils_engine::playground;
  using namespace submarine_coop;

  chunks::viewer_options options;
  options.window_title = "Submarine";
  options.overlay_title = "Submarine | GN09";
  options.overlay_summary = "Chase camera | the boat follows the captain's console";
  options.overlay_controls = "Tab cabin / chase | V deck | mouse orbit | Esc exit";
  options.width = 1200;
  options.height = 740;
  options.async_present = true;
  options.initial_overlay = false;
  options.seed = 7;
  options.chunk_cells = gn09_next::chunk_cells;
  options.window.horizontal_radius = options.window.vertical_radius = 3;
  options.workers = 4;
  options.arena_vertices = 5'000'000;
  options.underwater = true;
  options.rock_palette = true;
  options.ambient = 6.0f;
  options.lamp = 4.0f;
  options.fog_density = 0.008f;
  options.near_plane = .045f;
  std::string first_view = "cabin";
  std::string boat_set = (std::filesystem::path(SUBMARINE_BOATS) / "coastal/coastal_boat.tavl").string();
  uint32_t sonar_hz = interior::default_sonar_hz;

  CLI::App app{"Sail through GN09 from a working submarine cabin"};
  app.option_defaults()->always_capture_default();
  app.add_option("--seed", options.seed, "GN09 world seed");
  app.add_option("--workers", options.workers, "Chunk generation and collision workers")->check(CLI::Range(1, 6));
  app.add_option("--frames", options.frames, "Frame limit");
  app.add_option("--sonar-hz", sonar_hz, "Captain's sonar picture refresh rate")->check(CLI::Range(1u, interior::max_sonar_hz));
  app.add_option("--screenshot", options.screenshot, "Write the frame after --frames to this image (.png, .ppm, .avif)");
  app.add_flag("--fixed-step", options.fixed_step, "Advance time by 1/60 s per frame instead of the measured interval");
  app.add_flag("--validation", options.validation, "Enable Vulkan validation");
  bool fall = false;
  app.add_flag("--fall", fall, "Drop the crew member as the ragdoll on the first tick");
  app.add_option("--boat", boat_set, "The boat set: its TAVL with the GLB next to it");
  bool start_near_dock = false;
  app.add_flag("--dock-approach", start_near_dock, "Start just off a side dock, with a small offset and yaw error");
  std::string record_path, replay_path;
  const auto record_option = app.add_option("--record", record_path, "Write the session's ticks to this file");
  app.add_option("--replay", replay_path, "Play a recorded session: its seed, boat, start and window come from the file")
    ->check(CLI::ExistingFile)->excludes(record_option);
  app.add_option("--view", first_view, "The first view: from the crew member's eye, the deck from above or the chase camera")
    ->check(CLI::IsMember({"cabin", "deck", "chase"}));
  if (const auto code = pg::parse_cli(app, argc, argv)) return *code;
  if (!options.screenshot.empty() && options.frames == 0) options.frames = 1;

  // A replay builds the voyage of its recording: the tape's seed, boat set, start and collision window.
  std::optional<session_tape> tape;
  if (!replay_path.empty()) {
    tape.emplace(replay_path);
    const auto& header = tape->header();
    options.seed = header.seed;
    boat_set = boat_path(header.boat).string();
    start_near_dock = header.dock_approach;
    options.window.horizontal_radius = header.horizontal_radius;
    options.window.vertical_radius = header.vertical_radius;
    std::cout << std::format("submarine_coop replay '{}': seed {}, boat '{}'{}, {} ticks{}\n", replay_path, header.seed,
                             header.boat, header.dock_approach ? " at the dock" : "", tape->ticks().size(),
                             tape->truncated() ? " (the recording stopped inside the next one)" : "");
  }

  gn09_next::runtime world;
  const auto set = boat::load_boat(boat_set);
  boat::check_layout(set);
  const auto cabin_module = interior::load_cabin(SUBMARINE_CABIN_RESOURCES, set);
  // A boat with a dock lock may dock at the first side dock of the sectors around the start.
  const auto hatch = interior::dock_hatch_of(set);
  auto dock = hatch ? local_outpost(world, options.seed, *hatch, cabin_origin_of(set)) : std::nullopt;
  if (start_near_dock && !hatch) devils_engine::utils::error{}("submarine_coop: the boat set '{}' has no dock lock", set.name);
  if (start_near_dock && !dock) devils_engine::utils::error{}("submarine_coop seed {}: no side dock in the local sectors", options.seed);
  const auto start = tape ? tape->header().start : start_near_dock ? dock_approach(*dock) : starting_site(world, options.seed);
  options.start = start.position.key;
  options.start_offset_valid = true;
  options.start_offset = start.position.position;
  chunks::world_memory memory;
  options.memory = &memory;
  const devils_engine::kinesis::runtime physics;
  voyage trip(physics, world, set, cabin_module, options.seed, start, options.window, std::move(dock));
  std::optional<session_recorder> recorder;
  std::optional<session_replay> replay;
  bool content_matches = true;
  if (!record_path.empty()) {
    recorder.emplace(record_path, session_header{options.seed, boat_name(boat_set), start_near_dock, start,
                                                 int32_t(options.window.horizontal_radius),
                                                 int32_t(options.window.vertical_radius), 0, session_content(boat_set)});
  }
  if (tape) {
    content_matches = session_content(boat_set) == tape->header().content;
    if (!content_matches)
      std::cout << "submarine_coop replay: the boat set, the cabin module or GN09's generator changed since the recording; "
                   "the state may differ\n";
    replay.emplace(*tape);
  }
  voyage_view view(trip, first_view == "deck" ? viewpoint::deck : first_view == "chase" ? viewpoint::chase : viewpoint::cabin, fall,
                   recorder ? &*recorder : nullptr, replay ? &*replay : nullptr);
  if (tape) view.set_replay_ticks(tape->ticks().size());
  options.control = [&](const pg::camera_motion& input, const float dt, const float aspect) {
    return view.frame(input, dt, aspect);
  };
  options.scene = chunks::viewer_scene{
    .modules = {SUBMARINE_VOYAGE_RESOURCES, SUBMARINE_DECK_RESOURCES},
    .graph = "submarine_voyage",
    .bind_input = bind_input,
    .setup = [&view, &cabin_module, sonar_hz](auto& resources, auto& graphics, auto& assets) -> chunks::viewer_scene::frame_upload {
      auto screens = std::make_shared<interior::cabin_screens>(resources, graphics, assets, cabin_module, sonar_hz);
      return [&view, screens = std::move(screens)](auto& base, const auto& frame, const uint32_t width, const uint32_t height) {
        view.upload(*screens, base, frame, width, height);
      };
    }
  };
  const int result = chunks::run_viewer(options, [&](const auto&, uint64_t) { return trip.boat.factory(); });
  const auto& state = trip.room.state();
  const auto& hull = trip.boat.hull();
  const auto& stats = trip.boat.stats();
  std::cout << std::format("submarine_coop seed {}: {} hull ticks, {} cabin ticks, {} contacts, "
                         "position ({:.2f}, {:.2f}, {:.2f}), speed {:.2f} m/s, "
                         "cargo {}({:.2f}, {:.2f}, {:.2f}), optics {}\n",
    options.seed, hull.tick, state.tick, stats.contact_ticks, state.motion.position.x, state.motion.position.y,
    state.motion.position.z, glm::length(hull.linear_velocity),
    state.cargo_aboard ? "" : "lost at ", state.cargo_centre.x, state.cargo_centre.y, state.cargo_centre.z,
    state.crew.remote ? (state.ship.optics.light[state.ship.optics.device()] ? "lit" : "open") : "stowed");
  // The water at the end: the sea over the boat's floor and the water over the floor of each compartment.
  std::string levels;
  const auto& rooms = trip.room.structure().layout.compartments;
  for (size_t i = 0; i < rooms.size() && i < state.water.levels.size(); ++i)
    levels += std::format("{}{} {:.2f}", i == 0 ? "" : ", ", rooms[i].id, state.water.levels[i]);
  std::cout << std::format("submarine_coop water: sea {:.1f} m over the floor; {} m; crew {}\n", state.water.sea_depth, levels,
                           state.water.disabled ? "out of action" : "able");
  if (recorder) std::cout << std::format("submarine_coop record: {} ticks to '{}'\n", recorder->ticks(), record_path);
  if (replay) {
    std::cout << std::format("submarine_coop replay: {} of {} ticks played, {} hashes compared; ", replay->played(),
                             tape->ticks().size(), replay->hashes_compared());
    if (!replay->divergence()) std::cout << "the state matched the recording\n";
    else std::cout << std::format("the state differs from tick {}{}\n", *replay->divergence(),
                                  content_matches ? "" : " (the content changed since the recording)");
  }
  return result;
}
