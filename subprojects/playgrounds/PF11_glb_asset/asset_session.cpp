#include "asset_session.h"

#include "model_asset.h"

#include <algorithm>
#include <optional>
#include <span>

#include <tavl/deserialize.h>

#include <devils_engine/demiurg/resource_path.h>
#include <devils_engine/demiurg/synchronous_loader.h>
#include <devils_engine/utils/error.h>

namespace devils_engine::pf11 {
namespace {

constexpr std::string_view part_type = "gltf_parts";

struct export_config {
  std::string source;
  std::optional<std::string> name;
};

struct scene_config {
  std::string model;
  std::optional<std::string> clip;
  std::optional<std::vector<export_config>> exports;
};

struct clip_config {
  std::string name;
  std::string source;
};

template <typename T>
T read_config(playground::resource_session& session, const std::string& id) {
  tavl::parser parser;
  parser.add_default_operator();
  parser.flush(session.text(id));
  parser.finish();
  tavl::ct_context context;
  T config{};
  tavl::deserialize(parser, context, config);
  for (const auto& diagnostic : context.diagnostics) {
    utils::error{}("PF11 config '{}': TAVL {} for '{}' at {}:{}", id, tavl::to_string(diagnostic.error.type),
                   diagnostic.field, diagnostic.error.span.line + 1, diagnostic.error.span.column + 1);
  }
  return config;
}

} // namespace

asset_session::asset_session(const std::filesystem::path& module, const std::filesystem::path& overlay)
  : session_(module) {
  session_.register_text("scenes");
  session_.register_text("clips");
  auto& registry = session_.registry();
  registry.register_type<gltf_resource>("models", "glb,gltf");
  registry.register_type<gltf_part_resource>(std::string(part_type), "");
  registry.register_type<binary_resource>("textures", "png");
  registry.register_type<binary_resource>("buffers", "bin,glbin,glbuf");
  session_.parse({overlay, module});
}

scene_asset asset_session::load(const std::string_view scene) {
  const auto scene_id = demiurg::absolute_resource_path("", scene);
  const auto config = read_config<scene_config>(session_, scene_id);
  const auto model_id = demiurg::absolute_resource_path(scene_id, config.model);
  if (config.model.empty()) utils::error{}("PF11 scene '{}': model ID is empty", scene_id);
  auto& registry = session_.registry();
  auto* resource = registry.get<gltf_resource>(model_id);
  if (resource == nullptr) utils::error{}("PF11 scene '{}': missing glTF resource '{}'", scene_id, model_id);
  demiurg::synchronous_loader loader;
  if (!resource->usable()) {
    resource->prepare_dependencies(registry);
    loader.load(resource);
  }
  const auto& loaded = registry.require<gltf_resource>(model_id, "PF11 scene model");
  scene_asset result{&loaded, 0, {}};
  const auto prefix = model_id + ":";
  const auto publish = [&](const std::string_view selector, const gltf_element element) -> const gltf_part_resource& {
    const auto id = prefix + std::string(selector);
    auto* existing = registry.get<gltf_part_resource>(id);
    if (existing == nullptr) {
      existing = &static_cast<gltf_part_resource&>(registry.publish_subresource(*resource, selector, part_type));
      existing->element = element;
      loader.load(existing);
    } else if (existing->element != element || &existing->owner() != resource) {
      utils::error{}("PF11 scene '{}': conflicting exports for '{}'", scene_id, id);
    }
    const auto handle = registry.handle(id);
    if (std::ranges::find(result.parts, handle.hash, &demiurg::resource_handle::hash) == result.parts.end()) {
      result.parts.push_back(handle);
    }
    return registry.require<gltf_part_resource>(id, "PF11 glTF part");
  };

  const auto exports = config.exports ? std::span(*config.exports) : std::span<const export_config>{};
  for (const auto& entry : exports) {
    const auto element = loaded.select(entry.source);
    auto selector = entry.source;
    if (entry.name && !entry.name->empty()) {
      const auto& name = *entry.name;
      if (name.find_first_of("/:") != std::string::npos || name == "." || name == ".." ||
          std::ranges::all_of(name, [](const char c) { return c >= '0' && c <= '9'; })) {
        utils::error{}("PF11 scene '{}': invalid export name '{}' for '{}'", scene_id, name, entry.source);
      }
      selector.resize(selector.find('/') + 1);
      selector += name;
    }
    publish(selector, element);
  }

  if (config.clip && !config.clip->empty()) {
    const auto clip_id = demiurg::absolute_resource_path(scene_id, *config.clip);
    if (clip_id.starts_with(prefix)) {
      const auto selector = std::string_view(clip_id).substr(prefix.size());
      const auto* existing = registry.get<gltf_part_resource>(clip_id);
      const auto element = existing == nullptr ? loaded.select(selector) : existing->element;
      if (element.kind != gltf_kind::animation) {
        utils::error{}("PF11 scene '{}': '{}' must select an animation in '{}'", scene_id, clip_id, model_id);
      }
      result.clip = uint32_t(publish(selector, element).element.index + 1);
    } else {
      const auto binding = read_config<clip_config>(session_, clip_id);
      if (binding.source.empty()) utils::error{}("PF11 clip '{}': source name is empty", clip_id);
      const auto element = loaded.named_animation(binding.source);
      result.clip = uint32_t(publish("animations/" + std::to_string(element.index), element).element.index + 1);
    }
  }
  return result;
}

} // namespace devils_engine::pf11
