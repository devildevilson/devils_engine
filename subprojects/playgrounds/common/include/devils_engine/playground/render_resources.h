#pragma once

#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "resource_session.h"

namespace devils_engine::painter {
struct assets_base;
struct graphics_base;
struct render_config_storage;
}

namespace devils_engine::playground {

// The viewer owns this session for the lifetime of its graph and overlay.
class render_resources {
public:
  explicit render_resources(const std::filesystem::path& local, const std::filesystem::path& shared = {},
                            std::initializer_list<std::string_view> text_directories = {},
                            std::vector<std::pair<uint32_t, uint32_t>> overlay_charsets = {});
  explicit render_resources(std::initializer_list<std::filesystem::path> modules,
                            std::initializer_list<std::string_view> text_directories = {},
                            std::vector<std::pair<uint32_t, uint32_t>> overlay_charsets = {});
  explicit render_resources(std::span<const std::filesystem::path> modules,
                            std::initializer_list<std::string_view> text_directories = {},
                            std::vector<std::pair<uint32_t, uint32_t>> overlay_charsets = {});

  painter::render_config_storage prepare(painter::graphics_base& graphics);
  const std::string& text(std::string_view id);
  demiurg::resource_handle load_overlay_font(painter::assets_base& assets, std::string_view id = "fonts/crimson.roman");

private:
  resource_session session_;
};

} // namespace devils_engine::playground
