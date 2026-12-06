#include "devils_engine/playground/render_resources.h"

#include <utility>
#include <vector>

#include <devils_engine/demiurg/synchronous_loader.h>
#include <devils_engine/painter/glsl_source_file.h>
#include <devils_engine/painter/gpu_load_context.h>
#include <devils_engine/painter/graphics_base.h>
#include <devils_engine/painter/render_config_source.h>
#include <devils_engine/painter/shader_source_file.h>
#include <devils_engine/utils/core.h>
#include <devils_engine/visage/font_resource.h>

namespace devils_engine::playground {

render_resources::render_resources(const std::filesystem::path& local, const std::filesystem::path& shared,
                                   const std::initializer_list<std::string_view> text_directories,
                                   std::vector<std::pair<uint32_t, uint32_t>> overlay_charsets)
  : render_resources({local, shared}, text_directories, std::move(overlay_charsets)) {}

render_resources::render_resources(const std::initializer_list<std::filesystem::path> modules,
                                   const std::initializer_list<std::string_view> text_directories,
                                   std::vector<std::pair<uint32_t, uint32_t>> overlay_charsets)
  : render_resources(std::span<const std::filesystem::path>(modules), text_directories, std::move(overlay_charsets)) {}

render_resources::render_resources(const std::span<const std::filesystem::path> modules,
                                   const std::initializer_list<std::string_view> text_directories,
                                   std::vector<std::pair<uint32_t, uint32_t>> overlay_charsets)
  : session_(modules.empty() ? std::filesystem::current_path() : modules.front()) {
  auto& registry = session_.registry();
  registry.register_type<painter::render_config_source>("render_config", "tavl");
  registry.register_type<painter::glsl_source_file>("shaders", "glsl");
  registry.register_type<painter::shader_source_file>("spv", "spv");
  registry.register_type<painter::gpu_texture_resource, visage::font_resource>("fonts", visage::font_extensions, std::move(overlay_charsets));
  session_.register_text("ui", "lua");
  for (const auto directory : text_directories) session_.register_text(std::string(directory));
  session_.parse(modules);
}

painter::render_config_storage render_resources::prepare(painter::graphics_base& graphics) {
  const auto& registry = session_.registry();
  demiurg::synchronous_loader loader;
  if (loader.load_directory(registry, "render_config") == 0) {
    utils::error{}("playground module has no render_config resources");
  }
  if (loader.load_directory(registry, "shaders") == 0) {
    utils::error{}("playground module has no shader resources");
  }
  graphics.set_shader_source(&registry, "shaders/");
  return painter::build_render_config(&registry, "render_config/");
}

const std::string& render_resources::text(const std::string_view id) {
  return session_.text(id);
}

demiurg::resource_handle render_resources::load_overlay_font(painter::assets_base& assets, const std::string_view id) {
  auto& registry = session_.registry();
  auto* font = registry.get<visage::font_resource>(id);
  if (font == nullptr) utils::error{}("playground overlay font '{}' is missing", id);

  // Viewer startup owns both CPU preparation and the renderer's external upload step.
  demiurg::resource_loader loader;
  std::vector<demiurg::resource_loader::external_job> jobs;
  painter::gpu_load_context context{&assets, nullptr};
  loader.request(font, font->final_state());
  for (int32_t step = 0; step <= font->final_state(); ++step) {
    jobs.clear();
    if (loader.update(jobs) == 0) break;
    for (const auto& job : jobs) {
      job.res->load(utils::safe_handle_t(&context));
      loader.external_done(job.res);
    }
  }
  registry.require<visage::font_resource>(id, "playground overlay font");
  return registry.handle(id);
}

} // namespace devils_engine::playground
