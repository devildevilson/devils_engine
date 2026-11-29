#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include <glm/mat4x4.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

#include <devils_engine/demiurg/resource_base.h>

namespace devils_engine::pf11 {

constexpr uint32_t max_nodes = 1024;
constexpr uint32_t max_materials = 256;
constexpr uint32_t max_images = 16;

struct vertex {
  glm::vec4 position;
  glm::vec4 normal_material;
};

struct material {
  glm::vec4 color_roughness;
  glm::vec4 emissive_metallic;
  glm::ivec4 images{-1};
  glm::vec4 parameters{1.0f};
};

struct skin_vertex {
  glm::uvec4 joints;
  glm::vec4 weights;
};

struct skin {
  std::vector<uint32_t> joints;
  std::vector<glm::mat4> inverse_bind;
};

struct morph_target {
  std::vector<glm::vec3> positions;
  std::vector<glm::vec3> normals;
};

struct primitive {
  uint32_t first_vertex;
  uint32_t vertex_count;
  uint32_t node_index;
  int32_t skin_index;
  std::vector<skin_vertex> influences;
  std::vector<morph_target> targets;
};

struct node_transform {
  glm::vec3 translation;
  glm::quat rotation;
  glm::vec3 scale;
};

struct node {
  int32_t parent;
  bool has_matrix;
  glm::mat4 matrix;
  node_transform rest;
  size_t morph_offset;
  size_t morph_count;
};

enum class property { translation, rotation, scale, weights };

struct track {
  uint32_t node_index;
  property target;
  bool step;
  std::vector<float> times;
  std::vector<glm::vec4> values;
  std::vector<float> weight_values;
};

struct clip {
  std::string name;
  float duration = 0.0f;
  std::vector<track> tracks;
};

struct bounds {
  glm::vec3 min;
  glm::vec3 max;
};

struct model {
  std::vector<vertex> vertices;
  std::vector<glm::vec4> texcoords;
  std::vector<uint32_t> indices;
  std::vector<material> materials;
  std::vector<std::vector<uint8_t>> images;
  std::vector<skin> skins;
  std::vector<primitive> primitives;
  std::vector<float> rest_weights;
  std::vector<node> nodes;
  std::vector<uint32_t> scene_order;
  std::vector<clip> clips;
  size_t declared_joints = 0;

  void sample_pose(uint32_t clip_number, float time, std::span<node_transform> locals,
                   std::span<glm::mat4> matrices, std::span<float> weights) const;
  void deform(std::span<const glm::mat4> matrices, std::span<const float> weights,
              std::span<vertex> output) const;
  static bounds measure(std::span<const vertex> pose);
};

class glb_resource final : public demiurg::resource_interface {
public:
  glb_resource();

  model content;

  void load_cold(const utils::safe_handle_t&) override;
  void load_warm(const utils::safe_handle_t&) override {}
  void unload_hot(const utils::safe_handle_t&) override {}
  void unload_warm(const utils::safe_handle_t&) override { content = {}; }
};

} // namespace devils_engine::pf11
