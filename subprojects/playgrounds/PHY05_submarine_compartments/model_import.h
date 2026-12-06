#pragma once

#include <filesystem>

#include "lab.h"

namespace devils_engine::phy05 {

class glb_model {
public:
  explicit glb_model(const std::filesystem::path& path);
  ~glb_model();

  std::vector<triangle> mesh(std::string_view node) const;
  Vec3 origin(std::string_view node) const;

private:
  struct document;
  std::unique_ptr<document> data;
};

bounds extent_of(std::span<const triangle> faces);
volume_mesh closed_volume(std::vector<triangle> faces, std::string_view node);
std::vector<Vec3> footprint(std::span<const triangle> faces, std::string_view node);
std::vector<Vec3> intersect_footprints(std::vector<Vec3> subject, std::span<const Vec3> clip);

}
