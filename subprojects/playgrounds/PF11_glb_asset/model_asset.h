#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include <glm/mat3x3.hpp>
#include <glm/mat4x4.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>

#include <devils_engine/demiurg/resource_base.h>
#include <devils_engine/demiurg/resource_system.h>

struct cgltf_data;

namespace devils_engine::pf11 {

constexpr uint32_t max_nodes = 1024;
constexpr uint32_t max_materials = 256;
constexpr uint32_t max_images = 16;
constexpr size_t max_source_bytes = 32 * 1024 * 1024;
using asset_bytes = std::shared_ptr<const std::vector<uint8_t>>;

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
  std::string name;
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

struct pose_sample {
  uint32_t clip_number;
  float time;
};

struct model {
  std::string id;
  std::vector<vertex> vertices;
  std::vector<glm::vec4> texcoords;
  std::vector<uint32_t> indices;
  std::vector<material> materials;
  std::vector<asset_bytes> images;
  std::vector<skin> skins;
  std::vector<primitive> primitives;
  std::vector<float> rest_weights;
  std::vector<node> nodes;
  std::vector<uint32_t> scene_order;
  std::vector<clip> clips;
  size_t declared_joints = 0;

  void sample_pose(uint32_t clip_number, float time, std::span<node_transform> locals,
                   std::span<glm::mat4> matrices, std::span<float> weights,
                   std::span<const node_transform> sampled_trs = {}) const;
  glm::mat3 checked_normal_matrix(const glm::mat4& transform, uint32_t node_index, pose_sample sample) const;
  void deform(pose_sample sample, std::span<const glm::mat4> matrices, std::span<const float> weights,
              std::span<vertex> output) const;
  static bounds measure(std::span<const vertex> pose);
};

class binary_resource final : public demiurg::resource_interface {
public:
  binary_resource();
  asset_bytes bytes;

  void load_cold(const utils::safe_handle_t&) override;
  void load_warm(const utils::safe_handle_t&) override {}
  void unload_hot(const utils::safe_handle_t&) override {}
  void unload_warm(const utils::safe_handle_t&) override { bytes.reset(); }
};

enum class gltf_kind {
  scene, node, mesh, primitive, material, texture, image, sampler, skin, animation,
  camera, light, accessor, buffer_view, buffer, material_variant
};

struct gltf_element {
  gltf_kind kind;
  size_t index;
  size_t primitive_index = 0;

  bool operator==(const gltf_element&) const = default;
};

class gltf_resource final : public demiurg::resource_interface {
public:
  gltf_resource();
  ~gltf_resource() override;

  model content;
  void prepare_dependencies(const demiurg::resource_system& registry);
  gltf_element select(std::string_view selector) const;
  gltf_element named_animation(std::string_view name) const;

  // Views belong to this resource and are valid while it is usable.
  const cgltf_data& document() const;

  void load_cold(const utils::safe_handle_t&) override;
  void load_warm(const utils::safe_handle_t&) override {}
  void unload_hot(const utils::safe_handle_t&) override {}
  void unload_warm(const utils::safe_handle_t&) override;

private:
  struct source_data;
  std::unique_ptr<source_data> source_;
  std::unordered_map<std::string, demiurg::resource_handle> external_;
};

class gltf_part_resource final : public demiurg::resource_interface {
public:
  gltf_part_resource();
  gltf_element element{gltf_kind::scene, 0};

  const gltf_resource& owner() const;
  void load_cold(const utils::safe_handle_t&) override {}
  void load_warm(const utils::safe_handle_t&) override {}
  void unload_hot(const utils::safe_handle_t&) override {}
  void unload_warm(const utils::safe_handle_t&) override {}
};

} // namespace devils_engine::pf11
