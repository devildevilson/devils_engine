#include <devils_engine/lyricist/catalog_resources.h>

#include <algorithm>
#include <map>
#include <tuple>
#include <utility>

#include <devils_engine/demiurg/module_interface.h>
#include <devils_engine/demiurg/module_system.h>
#include <devils_engine/utils/error.h>

namespace devils_engine::lyricist {

catalog compile_resources(demiurg::module_system& modules, const catalog_schema& schema,
                          const std::string_view fallback, const std::span<const std::string_view> required_keys) {
  constexpr std::string_view directory = "localization/";
  std::vector<demiurg::resource_candidate> files;
  modules.discover_resources(files);
  std::erase_if(files, [directory](const auto& file) {
    return !file.path.starts_with(directory) || file.ext != "tavl";
  });
  std::ranges::sort(files, {}, [](const auto& file) {
    return std::tie(file.module_priority, file.path);
  });

  std::vector<catalog_layer> layers;
  std::map<std::tuple<uint32_t, std::string, std::string>, std::string> seen;
  for (const auto& file : files) {
    const auto relative = std::string_view(file.path).substr(directory.size());
    const auto slash = relative.find('/');
    if (slash == relative.npos || slash == 0) {
      utils::error{}("lyricist module '{}' file '{}': expected localization/<language>/<file>.tavl",
                     file.module_name, file.path);
    }
    const auto language = relative.substr(0, slash);
    if (file.list_index != UINT32_MAX) {
      utils::error{}("lyricist language '{}' module '{}' file '{}': expected translation keys at the top level, got resource list",
                     language, file.module_name, file.path);
    }
    auto layer = read_catalog_tavl({std::string(file.module_name), file.path}, language, file.module->load_text(file.path));
    for (const auto& item : layer.translations) {
      const auto [it, inserted] = seen.try_emplace({file.module_priority, item.language, item.key}, file.path);
      if (!inserted) {
        utils::error{}("lyricist language '{}' key '{}': module '{}' defines it in both '{}' and '{}'",
                       item.language, item.key, file.module_name, it->second, file.path);
      }
    }
    layers.push_back(std::move(layer));
  }
  return catalog::compile(schema, layers, fallback, required_keys);
}

} // namespace devils_engine::lyricist
