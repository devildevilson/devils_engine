#include "devils_engine/playground/resource_session.h"

#include <utility>
#include <vector>

#include <devils_engine/demiurg/folder_module.h>
#include <devils_engine/demiurg/synchronous_loader.h>
#include <devils_engine/utils/error.h>

namespace devils_engine::playground {
namespace {

class text_resource final : public demiurg::resource_interface {
public:
  std::string text;

  text_resource() {
    set_flag(demiurg::resource_flags::warm_and_hot_same, true);
  }

  void load_cold(const utils::safe_handle_t&) override {
    text = is_list_entry() ? list_section : module->load_text(path);
  }

  void load_warm(const utils::safe_handle_t&) override {}
  void unload_hot(const utils::safe_handle_t&) override {}
  void unload_warm(const utils::safe_handle_t&) override { text.clear(); }
};

} // namespace

resource_session::resource_session(const std::filesystem::path& first_module)
  : modules_(std::filesystem::absolute(first_module).root_path().generic_string()) {
  registry_.set_registered_segments_only(true);
}

void resource_session::register_text(std::string directory, std::string extensions) {
  registry_.register_type<text_resource>(std::move(directory), std::move(extensions));
}

void resource_session::parse(const std::initializer_list<std::filesystem::path> module_paths) {
  std::vector<demiurg::module_system::list_entry> entries;
  for (const auto& path : module_paths) {
    if (path.empty()) continue;
    const auto absolute = std::filesystem::absolute(path).lexically_normal();
    if (absolute.root_path().generic_string() != modules_.path()) {
      utils::error{}("playground module '{}' is outside resource root '{}'", path.generic_string(), modules_.path());
    }
    entries.push_back({absolute.relative_path().generic_string(), "", ""});
  }
  registry_.clear();
  modules_.load_modules(std::move(entries));
  registry_.parse_resources(&modules_);
  modules_.open_modules();
}

const std::string& resource_session::text(const std::string_view id) {
  auto* resource = registry_.get<text_resource>(id);
  if (resource == nullptr) {
    utils::error{}("playground text resource '{}' is missing from the module registry", id);
  }
  demiurg::synchronous_loader loader;
  loader.load(resource);
  return registry_.require<text_resource>(id, "playground text input").text;
}

std::optional<std::string> read_text_input(const std::filesystem::path& path) {
  std::error_code error;
  if (!std::filesystem::is_regular_file(path, error)) return std::nullopt;
  const auto absolute = std::filesystem::absolute(path);
  demiurg::folder_module source(absolute.parent_path().generic_string(), "CLI input");
  return source.load_text(absolute.filename().generic_string());
}

} // namespace devils_engine::playground
