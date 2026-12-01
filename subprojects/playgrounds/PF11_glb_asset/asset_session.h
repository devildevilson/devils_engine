#pragma once

#include <vector>

#include <devils_engine/playground/resource_session.h>

namespace devils_engine::pf11 {

class gltf_resource;

struct scene_asset {
  const gltf_resource* resource;
  uint32_t clip;
  std::vector<demiurg::resource_handle> parts;
};

class asset_session {
public:
  asset_session(const std::filesystem::path& module, const std::filesystem::path& overlay);
  scene_asset load(std::string_view scene);

private:
  playground::resource_session session_;
};

} // namespace devils_engine::pf11
