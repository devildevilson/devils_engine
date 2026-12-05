#include "exterior_view.h"

#include <exception>
#include <format>
#include <iostream>

#include "devils_engine/playground/chunk_viewer.h"
#include "devils_engine/playground/cli.h"
#include "runtime.h"

int main(int argc, char** argv) {
  try {
    namespace pg = devils_engine::playground;
    using namespace submarine_coop;
    chunks::viewer_options options;
    options.window_title = "submarine_coop";
    options.async_present = true;
    options.overlay_title = "Submarine";
    options.overlay_summary = "GN09 world | Jolt hull and streaming collision";
    options.overlay_controls = "W/S thrust | A/D turn | Q/E dive/rise | mouse orbit | Shift brake | G grid | U HUD | Esc quit";
    options.seed = 7;
    options.chunk_cells = gn09_next::chunk_cells;
    options.window.horizontal_radius = 3;
    options.window.vertical_radius = 3;
    options.workers = 4;
    options.arena_vertices = 5'000'000;
    options.underwater = true;
    options.rock_palette = true;
    options.ambient = 6.0f;
    options.lamp = 4.0f;
    options.fog_density = 0.008f;
    bool cruise = false;

    CLI::App app{"Pilot a submarine through the GN09 world"};
    app.option_defaults()->always_capture_default();
    app.add_option("--seed", options.seed, "World seed");
    app.add_option("--workers", options.workers, "Chunk generation and collision cooking workers")->check(CLI::Range(1, 6));
    app.add_option("--frames", options.frames, "Frame limit");
    app.add_flag("--validation", options.validation, "Enable Vulkan validation");
    app.add_flag("--cruise", cruise, "Hold forward thrust for a bounded demo");
    if (auto code = pg::parse_cli(app, argc, argv)) return *code;

    gn09_next::runtime world;
    const auto start = starting_site(world, options.seed);
    options.start = start.position.key;
    options.start_offset_valid = true;
    options.start_offset = start.position.position;
    chunks::world_memory memory;
    options.memory = &memory;
    const jolt_runtime physics_runtime;
    simulation boat(physics_runtime, world, options.seed, start, options.window);
    chase_camera camera(boat);
    double elapsed = 0;
    options.control = [&](const pg::camera_motion& input, const float dt, float) {
      const helm command{cruise ? 1.0f : input.forward, input.right, input.up, input.fast};
      elapsed += dt;
      while (elapsed >= tick_seconds) {
        boat.tick(command);
        elapsed -= tick_seconds;
      }
      return camera.frame(input);
    };
    const int result = chunks::run_viewer(options, [&boat](const auto&, const uint64_t) { return boat.factory(); });
    const auto& stats = boat.stats();
    std::cout << std::format("submarine_coop seed {}: {} physics ticks, {} chunks published ({} retired), "
                            "{} static bodies, {} contact ticks, {} origin shifts, "
                            "worst cooking {:.2f} ms, worst publication {:.2f} ms\n",
        options.seed, boat.hull().tick, stats.published, stats.unloaded, stats.static_bodies, stats.contact_ticks,
        stats.origin_shifts, stats.worst_cooking_ms, stats.worst_publication_ms);
    return result;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
