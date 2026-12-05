#pragma once

#include <filesystem>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include <devils_engine/demiurg/module_system.h>
#include <devils_engine/demiurg/resource_system.h>

namespace devils_engine::playground {

// One ordered registry for the authored inputs of a playground. Modules outlive the registry.
class resource_session {
public:
  explicit resource_session(const std::filesystem::path& first_module);

  void register_text(std::string directory, std::string extensions = "tavl");
  void parse(std::span<const std::filesystem::path> module_paths);
  void parse(std::initializer_list<std::filesystem::path> module_paths) {
    parse(std::span<const std::filesystem::path>(module_paths));
  }
  demiurg::resource_system& registry() noexcept { return registry_; }
  const std::string& text(std::string_view id);

private:
  demiurg::module_system modules_;
  demiurg::resource_system registry_;
};

// CLI arguments can name a specific input outside the packaged modules.
std::optional<std::string> read_text_input(const std::filesystem::path& path);

} // namespace devils_engine::playground
