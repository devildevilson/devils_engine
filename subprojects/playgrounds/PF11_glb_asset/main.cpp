#include "asset_session.h"
#include "model_asset.h"
#include "pose_player.h"
#include "viewer.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <devils_engine/demiurg/folder_module.h>
#include <devils_engine/demiurg/synchronous_loader.h>
#include <devils_engine/playground/cli.h>
#include <devils_engine/utils/error.h>

namespace {

using namespace devils_engine;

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
  asset.deform({0, 0.0f}, matrices, weights, pose);
  const auto b = pf11::model::measure(pose);
  std::cout << "  Rest bounds (m): [" << b.min.x << ", " << b.min.y << ", " << b.min.z << "] .. ["
            << b.max.x << ", " << b.max.y << ", " << b.max.z << "]\n";
  for (uint32_t i = 1; i <= asset.clips.size(); ++i) {
    const auto duration = asset.clips[i - 1].duration;
    pf11::pose_player player(asset, i);
    player.sample(0.0f, matrices, weights);
    asset.deform({i, 0.0f}, matrices, weights, pose);
    const auto first = pose;
    const auto first_weights = weights;
    size_t vertices_changed = 0;
    size_t weights_changed = 0;
    float max_displacement_squared = 0.0f;
    float max_delta_squared = 0.0f;
    std::vector<pf11::vertex> reference(asset.vertices.size());
    for (float fraction : {0.25f, 0.5f, 0.75f, 1.0f}) {
      const float time = duration * fraction;
      player.sample(time, matrices, weights);
      const pf11::pose_sample sample{i, time};
      asset.deform(sample, matrices, weights, pose);
      pf11::model::measure(pose);
      size_t moved = 0;
      for (size_t j = 0; j < pose.size(); ++j) {
        const auto displacement = glm::vec3(pose[j].position - first[j].position);
        moved += displacement != glm::vec3(0.0f);
        max_displacement_squared = std::max(max_displacement_squared, glm::dot(displacement, displacement));
      }
      size_t animated_weights = 0;
      for (size_t j = 0; j < weights.size(); ++j) animated_weights += weights[j] != first_weights[j];
      vertices_changed = std::max(vertices_changed, moved);
      weights_changed = std::max(weights_changed, animated_weights);
      if (player.uses_ozz()) {
        asset.sample_pose(i, time, locals, matrices, weights);
        asset.deform(sample, matrices, weights, reference);
        for (size_t j = 0; j < pose.size(); ++j) {
          const auto delta = glm::vec3(pose[j].position - reference[j].position);
          max_delta_squared = std::max(max_delta_squared, glm::dot(delta, delta));
        }
      }
    }
    std::cout << "  Clip " << i << ": up to " << vertices_changed << " vertices and " << weights_changed
              << " morph weights changed in sampled poses (" << (player.uses_ozz() ? "Ozz" : "glTF channels") << ")\n";
    std::cout << "    Max sampled vertex displacement: " << std::sqrt(max_displacement_squared) << " m\n";
    if (player.uses_ozz()) {
      std::cout << "    Max vertex deviation from glTF sampler: " << std::sqrt(max_delta_squared) << " m\n";
    }
  }
}

} // namespace

int main(const int argc, char** argv) try {
  using namespace devils_engine;
  CLI::App app{"PF11 — GLB materials, skinning and morph animation"};
  std::string input_path = PF11_DEFAULT_MODEL;
  std::string module;
  std::string overlay;
  std::string scene = "scenes/demo";
  pf11::view_options view;
  float fixed_time = 0.0f;
  bool inspect = false;
  auto* model_option = app.add_option("--model", input_path, "Self-contained GLB or glTF file")->capture_default_str();
  auto* module_option = app.add_option("--module", module, "Load a scene from this demiurg module")->excludes(model_option);
  app.add_option("--overlay", overlay, "Higher priority module")->needs(module_option);
  app.add_option("--scene", scene, "TAVL scene ID in the selected module")->needs(module_option);
  app.add_option("--clip", view.clip, "Clip number (1-based, 0 shows the rest pose)");
  app.add_option("--time", fixed_time, "Freeze the clip at this time in seconds")
    ->check(playground::finite_number)->check(CLI::NonNegativeNumber);
  auto* frames_option = app.add_option("--frames", view.frames, "Stop after this many rendered frames (0 is interactive)");
  app.add_option("--skinning", view.skinning, "Vertex deformation backend (gpu or cpu)")
    ->transform(CLI::CheckedTransformer(std::map<std::string, pf11::skinning_mode>{
      {"cpu", pf11::skinning_mode::cpu}, {"gpu", pf11::skinning_mode::gpu}}));
  app.add_flag("--profile", view.profile, "Report CPU stages, animation bytes and GPU model pass timings")
    ->needs(frames_option);
  app.add_option("--dump", view.dump, "Save a PNG or PPM capture");
  app.add_flag("--inspect", inspect, "Report model and sample each clip without opening a window");
  app.add_flag("--validation", view.validation, "Enable Vulkan validation");
  if (const auto result = playground::parse_cli(app, argc, argv)) return *result;
  if (view.profile && (view.frames == 0 || inspect || !view.dump.empty())) {
    std::cerr << "--profile needs a positive --frames and a normal rendered run\n";
    return 2;
  }
  if (app.count("--time")) view.fixed_time = fixed_time;

  std::unique_ptr<demiurg::folder_module> source;
  pf11::gltf_resource direct;
  std::unique_ptr<pf11::asset_session> session;
  const pf11::gltf_resource* resource = nullptr;
  uint32_t selected = 0;
  if (module.empty()) {
    const auto file = std::filesystem::absolute(input_path).lexically_normal();
    std::error_code error;
    const auto size = std::filesystem::file_size(file, error);
    if (error) utils::error{}("PF11 glTF '{}': {}", file.generic_string(), error.message());
    const auto extension = file.extension().generic_string();
    if ((extension != ".glb" && extension != ".gltf") || size == 0 || size > pf11::max_source_bytes) {
      utils::error{}("PF11 glTF '{}': expected .glb or .gltf with size in [1, {}], got {} bytes",
                     file.generic_string(), pf11::max_source_bytes, size);
    }
    source = std::make_unique<demiurg::folder_module>(file.parent_path().generic_string(), "PF11 input");
    direct.set(file.filename().generic_string(), "PF11 input", file.stem().generic_string(), extension.substr(1));
    direct.module = source.get();
    direct.raw_size = size;
    demiurg::synchronous_loader loader;
    loader.load(&direct);
    resource = &direct;
    selected = direct.content.clips.empty() ? 0 : 1;
  } else {
    session = std::make_unique<pf11::asset_session>(module, overlay);
    const auto loaded = session->load(scene);
    resource = loaded.resource;
    selected = loaded.clip;
    std::cout << "PF11 scene '" << scene << "': model '" << resource->id << "', clip " << selected << '\n';
    for (const auto* dep : resource->dependencies) {
      std::cout << "  dependency '" << dep->id << "' from " << dep->module_name << '\n';
    }
    if (inspect) {
      for (const auto& handle : loaded.parts) {
        const auto* part = handle.get<pf11::gltf_part_resource>();
        std::cout << "  part '" << part->id << "' -> index " << part->element.index;
        if (part->element.kind == pf11::gltf_kind::primitive) std::cout << '/' << part->element.primitive_index;
        std::cout << '\n';
      }
    }
  }
  report(resource->content);
  if (inspect) {
    inspect_poses(resource->content);
    return 0;
  }

  if (!app.count("--clip")) view.clip = selected;
  if (view.clip > resource->content.clips.size()) {
    utils::error{}("PF11 glTF '{}': requested clip {}, supported range is 0..{}", resource->id, view.clip, resource->content.clips.size());
  }
  if (!view.dump.empty() && view.frames == 0) view.frames = 1;
  view.title = resource->id;
  return pf11::run_viewer(resource->content, view);
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
