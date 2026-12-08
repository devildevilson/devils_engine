#include "lab.h"
#include "viewer.h"

#include <algorithm>

#include "devils_engine/playground/cli.h"
#include "devils_engine/utils/error.h"

int main(const int argc, const char* const* argv) {
  using namespace devils_engine;
  phy05::viewer_options options;
  std::string layout_path;
  std::string deck;
  std::optional<float> depth;
  bool layout_report = false;
  bool verify = false;
  CLI::App app{"PHY05 - watertight compartments, passage clearance and repair"};
  app.add_option("--frames", options.frames, "Maximum rendered frames, 0 runs interactively");
  app.add_flag("--cutaway", options.cutaway, "Start with the overhead cutaway");
  app.add_flag("--section", options.section, "Start with the transverse section looking from stern to bow");
  app.add_flag("--validation", options.validation, "Enable Vulkan validation");
  app.add_flag("--fall", options.fall, "Fall as a ragdoll on the first simulation step");
  app.add_option("--layout", layout_path, "Read a different TAVL boat layout");
  app.add_option("--deck", deck, "Start on the plan of this imported deck ID");
  app.add_option("--depth", depth, "Metres of water above the pool surface; overrides the layout");
  app.add_flag("--layout-report", layout_report, "Measure approximate assignments inside the pressure hull without opening a window");
  app.add_flag("--verify-layout", verify, "Check collision, standing spawn and declared repair sightlines without opening a window");
  if (const auto result = playground::parse_cli(app, argc, argv)) return *result;

  auto layout = phy05::parse_layout(phy05::read_layout_source(layout_path),
    layout_path.empty() ? "layout/capsule" : layout_path);
  if (depth) {
    if (!(*depth >= 0 && *depth <= 256)) utils::error{}("PHY05: --depth {} must be within 0–256 m", *depth);
    layout.depth = *depth;
  }
  if (layout_report) phy05::print_layout_report(layout);
  if (verify) {
    const kinesis::runtime jolt;
    phy05::verify_layout(layout);
    return 0;
  }
  if (layout_report) return 0;
  if (!deck.empty()) {
    const auto found = std::ranges::find(layout.decks, deck, &phy05::deck_plan::id);
    if (found == layout.decks.end()) utils::error{}("PHY05: layout '{}' has no deck '{}'", layout.name, deck);
    options.deck = size_t(found - layout.decks.begin());
  }
  const kinesis::runtime jolt;
  phy05::run_viewer(options, layout);
}
