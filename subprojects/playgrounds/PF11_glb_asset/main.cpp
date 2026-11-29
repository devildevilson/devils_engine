#include "model_asset.h"
#include "viewer.h"

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

#include <devils_engine/demiurg/folder_module.h>
#include <devils_engine/demiurg/synchronous_loader.h>
#include <devils_engine/playground/cli.h>
#include <devils_engine/utils/error.h>

namespace {

using namespace devils_engine;
constexpr uintmax_t max_glb_bytes = 32 * 1024 * 1024;

void report(const pf11::model& asset) {
  std::cout << "PF11: " << asset.nodes.size() << " nodes, " << asset.primitives.size() << " primitives, "
            << asset.vertices.size() << " vertices, " << asset.indices.size() / 3 << " triangles, "
            << asset.materials.size() - 1 << " materials, " << asset.images.size() << " images, "
            << asset.skins.size() << " skins, " << asset.declared_joints << " declared skin joints\n";
  for (size_t i = 0; i < asset.clips.size(); ++i) {
    const auto& clip = asset.clips[i];
    std::cout << "  " << i + 1 << "  " << clip.name << "  " << clip.duration << " s  " << clip.tracks.size() << " channels\n";
  }
}

void inspect_poses(const pf11::model& asset) {
  std::vector<pf11::node_transform> locals(asset.nodes.size());
  std::vector<glm::mat4> matrices(asset.nodes.size());
  std::vector<float> weights(asset.rest_weights.size());
  std::vector<pf11::vertex> pose(asset.vertices.size());
  asset.sample_pose(0, 0.0f, locals, matrices, weights);
  asset.deform(matrices, weights, pose);
  const auto b = pf11::model::measure(pose);
  std::cout << "  Rest bounds (m): [" << b.min.x << ", " << b.min.y << ", " << b.min.z << "] .. ["
            << b.max.x << ", " << b.max.y << ", " << b.max.z << "]\n";
  for (uint32_t i = 1; i <= asset.clips.size(); ++i) {
    const auto duration = asset.clips[i - 1].duration;
    asset.sample_pose(i, 0.0f, locals, matrices, weights);
    asset.deform(matrices, weights, pose);
    const auto first = pose;
    const auto first_weights = weights;
    size_t vertices_changed = 0;
    size_t weights_changed = 0;
    for (float fraction : {0.25f, 0.5f, 0.75f, 1.0f}) {
      asset.sample_pose(i, duration * fraction, locals, matrices, weights);
      asset.deform(matrices, weights, pose);
      pf11::model::measure(pose);
      size_t moved = 0;
      for (size_t j = 0; j < pose.size(); ++j) moved += glm::vec3(pose[j].position) != glm::vec3(first[j].position);
      size_t animated_weights = 0;
      for (size_t j = 0; j < weights.size(); ++j) animated_weights += weights[j] != first_weights[j];
      vertices_changed = std::max(vertices_changed, moved);
      weights_changed = std::max(weights_changed, animated_weights);
    }
    std::cout << "  Clip " << i << ": up to " << vertices_changed << " vertices and " << weights_changed
              << " morph weights changed in sampled poses\n";
  }
}

} // namespace

int main(const int argc, char** argv) try {
  using namespace devils_engine;
  CLI::App app{"PF11 — GLB materials, skinning and morph animation"};
  std::string input_path = PF11_DEFAULT_MODEL;
  pf11::view_options view;
  float fixed_time = 0.0f;
  bool inspect = false;
  app.add_option("--model", input_path, "Self-contained GLB file")->capture_default_str();
  app.add_option("--clip", view.clip, "Clip number (1-based, 0 shows the rest pose)");
  app.add_option("--time", fixed_time, "Freeze the clip at this time in seconds")
    ->check(playground::finite_number)->check(CLI::NonNegativeNumber);
  app.add_option("--frames", view.frames, "Stop after this many rendered frames (0 is interactive)");
  app.add_option("--dump", view.dump, "Save a PNG or PPM capture");
  app.add_flag("--inspect", inspect, "Report model and sample each clip without opening a window");
  app.add_flag("--validation", view.validation, "Enable Vulkan validation");
  if (const auto result = playground::parse_cli(app, argc, argv)) return *result;
  if (app.count("--time")) view.fixed_time = fixed_time;

  const auto file = std::filesystem::absolute(input_path).lexically_normal();
  std::error_code error;
  const auto size = std::filesystem::file_size(file, error);
  if (error) utils::error{}("PF11 GLB '{}': {}", file.generic_string(), error.message());
  if (file.extension() != ".glb" || size < 20 || size > max_glb_bytes) {
    utils::error{}("PF11 GLB '{}': expected .glb with size in [20, {}], got {} bytes", file.generic_string(), max_glb_bytes, size);
  }

  // An explicit CLI asset uses the same file module and staging as packaged assets, scoped to one file.
  demiurg::folder_module source(file.parent_path().generic_string(), "PF11 input");
  pf11::glb_resource resource;
  const auto file_name = file.filename().generic_string();
  const auto asset_id = file.stem().generic_string();
  resource.set(file_name, "PF11 input", asset_id, "glb");
  resource.module = &source;
  resource.raw_size = static_cast<size_t>(size);
  demiurg::synchronous_loader loader;
  loader.load(&resource);
  report(resource.content);
  if (inspect) {
    inspect_poses(resource.content);
    return 0;
  }

  if (!app.count("--clip") && !resource.content.clips.empty()) view.clip = 1;
  if (view.clip > resource.content.clips.size()) {
    utils::error{}("PF11 GLB '{}': requested clip {}, supported range is 0..{}", input_path, view.clip, resource.content.clips.size());
  }
  if (!view.dump.empty() && view.frames == 0) view.frames = 1;
  view.title = asset_id;
  return pf11::run_viewer(resource.content, view);
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
