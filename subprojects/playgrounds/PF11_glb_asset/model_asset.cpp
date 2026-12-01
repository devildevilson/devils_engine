#include <cgltf.h>

#include "model_asset.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <limits>
#include <memory>
#include <numeric>
#include <string_view>
#include <utility>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <glm/mat3x3.hpp>

#include <devils_engine/demiurg/module_interface.h>
#include <devils_engine/demiurg/resource_path.h>
#include <devils_engine/utils/error.h>

namespace devils_engine::pf11 {
namespace {

constexpr size_t max_vertices = 500'000;
constexpr size_t max_indices = 3'000'000;
constexpr size_t max_keys = 1'000'000;
constexpr size_t max_morph_vertices = 2'000'000;

glm::quat as_quaternion(const glm::vec4 value) {
  return glm::normalize(glm::quat(value.w, value.x, value.y, value.z));
}

template <typename T>
bool finite(const T& vec) {
  for (glm::length_t i = 0; i < vec.length(); ++i) {
    if (!std::isfinite(vec[i])) return false;
  }
  return true;
}

std::vector<float> unpack(const cgltf_accessor* accessor, const cgltf_type type, const size_t count,
                          const std::string_view role, const std::string_view id, const bool allow_integers = false) {
  if (accessor == nullptr || accessor->type != type || accessor->count != count ||
      (!allow_integers && accessor->component_type != cgltf_component_type_r_32f) || count == 0) {
    utils::error{}("PF11 GLB '{}': invalid {} accessor", id, role);
  }
  const size_t size = count * cgltf_num_components(type);
  std::vector<float> values(size);
  if (cgltf_accessor_unpack_floats(accessor, values.data(), size) != size ||
      !std::ranges::all_of(values, [](float f) { return std::isfinite(f); })) {
    utils::error{}("PF11 GLB '{}': could not unpack finite {} values", id, role);
  }
  return values;
}

std::vector<glm::vec3> morph_values(const cgltf_morph_target& target, const cgltf_attribute_type type,
                                   const size_t count, const std::string_view id) {
  for (size_t i = 0; i < target.attributes_count; ++i) {
    const auto& attr = target.attributes[i];
    if (attr.type != type) continue;
    const auto data = unpack(attr.data, cgltf_type_vec3, count, "morph delta", id);
    std::vector<glm::vec3> values(count);
    for (size_t v = 0; v < count; ++v) values[v] = glm::make_vec3(data.data() + v * 3);
    return values;
  }
  return {};
}

void append_primitive(model& out, const cgltf_data& source, const cgltf_primitive& primitive,
                      const uint32_t node_index, size_t& morph_budget, const std::string_view id) {
  if (primitive.type != cgltf_primitive_type_triangles || primitive.has_draco_mesh_compression) {
    utils::error{}("PF11 GLB '{}': node {} requires ordinary triangle primitives", id, node_index);
  }
  const auto* position = cgltf_find_accessor(&primitive, cgltf_attribute_type_position, 0);
  const auto* normal = cgltf_find_accessor(&primitive, cgltf_attribute_type_normal, 0);
  const size_t count = position == nullptr ? 0 : position->count;
  const size_t index_count = primitive.indices == nullptr ? count : primitive.indices->count;
  if (count > max_vertices - out.vertices.size() || index_count > max_indices - out.indices.size() ||
      index_count == 0 || index_count % 3 != 0) {
    utils::error{}("PF11 GLB '{}': node {} has {} vertices and {} indices; triangle budgets {}/{}",
                   id, node_index, count, index_count, max_vertices, max_indices);
  }
  const auto positions = unpack(position, cgltf_type_vec3, count, "POSITION", id);
  const auto normals = unpack(normal, cgltf_type_vec3, count, "NORMAL", id);
  const auto* uv = cgltf_find_accessor(&primitive, cgltf_attribute_type_texcoord, 0);
  const auto texcoords = uv == nullptr ? std::vector<float>{} : unpack(uv, cgltf_type_vec2, count, "TEXCOORD_0", id, true);
  const float material_index = primitive.material == nullptr ? float(source.materials_count)
    : float(primitive.material - source.materials);
  if (uv == nullptr && glm::any(glm::greaterThanEqual(out.materials[size_t(material_index)].images, glm::ivec4(0)))) {
    utils::error{}("PF11 GLB '{}': textured primitive on node {} needs TEXCOORD_0", id, node_index);
  }
  const uint32_t first_vertex = static_cast<uint32_t>(out.vertices.size());
  for (size_t i = 0; i < count; ++i) {
    out.vertices.push_back({
      glm::vec4(glm::make_vec3(positions.data() + i * 3), 1.0f),
      glm::vec4(glm::make_vec3(normals.data() + i * 3), material_index)});
    out.texcoords.emplace_back(uv == nullptr ? glm::vec2(0.0f) : glm::make_vec2(texcoords.data() + i * 2), 0.0f, 0.0f);
  }

  const size_t first_index = out.indices.size();
  out.indices.resize(first_index + index_count);
  auto indices = std::span(out.indices).subspan(first_index);
  if (primitive.indices == nullptr) {
    std::iota(indices.begin(), indices.end(), 0u);
  } else if (cgltf_accessor_unpack_indices(primitive.indices, indices.data(), sizeof(uint32_t), index_count) != index_count) {
    utils::error{}("PF11 GLB '{}': node {} index unpack failed", id, node_index);
  }
  for (auto& index : indices) {
    if (index >= count) utils::error{}("PF11 GLB '{}': node {} index {} exceeds {} vertices", id, node_index, index, count);
    index += first_vertex;
  }
  const auto* source_skin = source.nodes[node_index].skin;
  auto& part = out.primitives.emplace_back(pf11::primitive{first_vertex, static_cast<uint32_t>(count), node_index,
    source_skin == nullptr ? -1 : int32_t(source_skin - source.skins), {}, {}});
  if (source_skin != nullptr) {
    if (cgltf_find_accessor(&primitive, cgltf_attribute_type_joints, 1) != nullptr ||
        cgltf_find_accessor(&primitive, cgltf_attribute_type_weights, 1) != nullptr) {
      utils::error{}("PF11 GLB '{}': node {} needs more than four skin influences per vertex", id, node_index);
    }
    const auto joints = unpack(cgltf_find_accessor(&primitive, cgltf_attribute_type_joints, 0),
                               cgltf_type_vec4, count, "JOINTS_0", id, true);
    const auto weights = unpack(cgltf_find_accessor(&primitive, cgltf_attribute_type_weights, 0),
                                cgltf_type_vec4, count, "WEIGHTS_0", id, true);
    part.influences.reserve(count);
    for (size_t i = 0; i < count; ++i) {
      const auto js = glm::make_vec4(joints.data() + i * 4);
      const auto ws = glm::make_vec4(weights.data() + i * 4);
      const float total = ws.x + ws.y + ws.z + ws.w;
      if (glm::any(glm::lessThan(js, glm::vec4(0))) ||
          glm::any(glm::greaterThanEqual(js, glm::vec4(float(source_skin->joints_count)))) ||
          glm::any(glm::notEqual(js, glm::floor(js))) ||
          glm::any(glm::lessThan(ws, glm::vec4(0))) || !std::isfinite(total) || total <= 0.0f) {
        utils::error{}("PF11 GLB '{}': node {} vertex {} has invalid skin influences", id, node_index, i);
      }
      part.influences.push_back({glm::uvec4(js), ws / total});
    }
  }
  if (primitive.targets_count > morph_budget / count) {
    utils::error{}("PF11 GLB '{}': node {} exceeds the remaining morph vertex budget {}", id, node_index, morph_budget);
  }
  morph_budget -= primitive.targets_count * count;
  for (size_t i = 0; i < primitive.targets_count; ++i) {
    const auto& target = primitive.targets[i];
    part.targets.push_back({morph_values(target, cgltf_attribute_type_position, count, id),
                            morph_values(target, cgltf_attribute_type_normal, count, id)});
  }
}

void append_clip(model& out, const cgltf_data& source, const cgltf_animation& animation,
                 size_t& remaining_keys, const std::string_view id) {
  clip result;
  result.name = animation.name == nullptr ? "Unnamed clip" : animation.name;
  for (size_t i = 0; i < animation.channels_count; ++i) {
    const auto& channel = animation.channels[i];
    if (channel.target_node == nullptr ||
        (channel.target_node->has_matrix && channel.target_path != cgltf_animation_path_type_weights)) {
      utils::error{}("PF11 GLB '{}': clip '{}' channel {} needs a TRS node", id, result.name, i);
    }
    track output;
    output.node_index = static_cast<uint32_t>(channel.target_node - source.nodes);
    switch (channel.target_path) {
      case cgltf_animation_path_type_translation: output.target = property::translation; break;
      case cgltf_animation_path_type_rotation: output.target = property::rotation; break;
      case cgltf_animation_path_type_scale: output.target = property::scale; break;
      case cgltf_animation_path_type_weights: output.target = property::weights; break;
      default: utils::error{}("PF11 GLB '{}': clip '{}' channel {} uses an unsupported target", id, result.name, i);
    }
    const auto& sampler = *channel.sampler;
    output.step = sampler.interpolation == cgltf_interpolation_type_step;
    const size_t count = sampler.input->count;
    const auto& node = out.nodes[output.node_index];
    const size_t channels = output.target == property::weights ? node.morph_count : 1;
    if ((!output.step && sampler.interpolation != cgltf_interpolation_type_linear) ||
        channels == 0 || count > remaining_keys / channels) {
      utils::error{}("PF11 GLB '{}': clip '{}' channel {} needs LINEAR/STEP and at most {} more keys",
                     id, result.name, i, remaining_keys);
    }
    remaining_keys -= count * channels;
    output.times = unpack(sampler.input, cgltf_type_scalar, count, "animation times", id);
    if (output.times.front() < 0.0f ||
        std::adjacent_find(output.times.begin(), output.times.end(), std::greater_equal<float>{}) != output.times.end()) {
      utils::error{}("PF11 GLB '{}': clip '{}' channel {} needs strictly increasing nonnegative times", id, result.name, i);
    }
    result.duration = std::max(result.duration, output.times.back());
    if (output.target == property::weights) {
      output.weight_values = unpack(sampler.output, cgltf_type_scalar, count * channels, "morph weights", id);
      result.tracks.push_back(std::move(output));
      continue;
    }
    const bool rotation = output.target == property::rotation;
    const auto type = rotation ? cgltf_type_vec4 : cgltf_type_vec3;
    const auto values = unpack(sampler.output, type, count, "animation values", id);
    output.values.reserve(count);
    for (size_t key = 0; key < count; ++key) {
      const auto* value = values.data() + key * cgltf_num_components(type);
      const auto v = rotation ? glm::make_vec4(value) : glm::vec4(glm::make_vec3(value), 0.0f);
      if (rotation && glm::dot(v, v) < 1e-8f) {
        utils::error{}("PF11 GLB '{}': clip '{}' channel {} has a zero quaternion", id, result.name, i);
      }
      output.values.push_back(v);
    }
    result.tracks.push_back(std::move(output));
  }
  out.clips.push_back(std::move(result));
}

int32_t image_slot(const cgltf_data& source, const cgltf_texture_view& view, const std::string_view id) {
  if (view.texture == nullptr) return -1;
  const auto* image = view.texture->image;
  if (image == nullptr || view.texcoord != 0 || view.has_transform) {
    utils::error{}("PF11 glTF '{}': texture needs a PNG and untransformed TEXCOORD_0", id);
  }
  return int32_t(image - source.images);
}

asset_bytes external_bytes(const auto& external, const std::string_view id, const char* uri) {
  const auto found = external.find(uri);
  auto* resource = found == external.end() ? nullptr : found->second.template get<binary_resource>();
  if (resource == nullptr || !resource->usable() || !resource->bytes) {
    utils::error{}("PF11 glTF '{}': URI '{}' needs a ready demiurg dependency", id, uri);
  }
  return resource->bytes;
}

model import_model(const cgltf_data& source, const std::string_view id, const auto& external) {
  if (source.nodes_count > max_nodes || source.materials_count >= max_materials || source.extensions_required_count != 0) {
    utils::error{}("PF11 GLB '{}': got {} nodes, {} materials and {} required extensions; limits are {}/{}/0",
                   id, source.nodes_count, source.materials_count, source.extensions_required_count,
                   max_nodes, max_materials - 1);
  }
  const auto* scene = source.scene != nullptr ? source.scene : source.scenes;
  if (scene == nullptr) utils::error{}("PF11 GLB '{}': no scene to display", id);

  model out;
  out.id = id;
  if (source.images_count > max_images) {
    utils::error{}("PF11 GLB '{}': got {} images, limit is {}", id, source.images_count, max_images);
  }
  for (size_t i = 0; i < source.images_count; ++i) {
    const auto& image = source.images[i];
    if (image.uri != nullptr) {
      out.images.push_back(external_bytes(external, id, image.uri));
      continue;
    }
    if (image.buffer_view == nullptr || image.mime_type == nullptr || std::string_view(image.mime_type) != "image/png") {
      utils::error{}("PF11 glTF '{}': image {} needs a PNG", id, i);
    }
    const auto* bytes = cgltf_buffer_view_data(image.buffer_view);
    if (bytes == nullptr || image.buffer_view->size == 0) utils::error{}("PF11 GLB '{}': image {} is empty", id, i);
    out.images.push_back(std::make_shared<const std::vector<uint8_t>>(bytes, bytes + image.buffer_view->size));
  }
  for (size_t i = 0; i < source.materials_count; ++i) {
    const auto& input = source.materials[i];
    const auto& pbr = input.pbr_metallic_roughness;
    if (input.alpha_mode != cgltf_alpha_mode_opaque || input.unlit || input.has_pbr_specular_glossiness) {
      utils::error{}("PF11 GLB '{}': material {} needs opaque metallic-roughness shading", id, i);
    }
    const material decoded{glm::vec4(glm::make_vec3(pbr.base_color_factor), pbr.roughness_factor),
      glm::vec4(glm::make_vec3(input.emissive_factor), pbr.metallic_factor),
      glm::ivec4(image_slot(source, pbr.base_color_texture, id), image_slot(source, pbr.metallic_roughness_texture, id),
                 image_slot(source, input.normal_texture, id), image_slot(source, input.emissive_texture, id)),
      glm::vec4(input.normal_texture.scale, 0.0f, 0.0f, 0.0f)};
    if (!finite(decoded.color_roughness) || !finite(decoded.emissive_metallic)) {
      utils::error{}("PF11 GLB '{}': material {} has nonfinite factors", id, i);
    }
    out.materials.push_back(decoded);
  }
  out.materials.push_back({glm::vec4(1.0f), glm::vec4(0.0f, 0.0f, 0.0f, 1.0f)});

  for (size_t i = 0; i < source.nodes_count; ++i) {
    const auto& input = source.nodes[i];
    const auto* mesh = input.mesh;
    const size_t count = mesh != nullptr && mesh->primitives_count > 0 ? mesh->primitives[0].targets_count : 0;
    out.nodes.push_back({input.name == nullptr ? "<unnamed>" : input.name,
      input.parent == nullptr ? -1 : int32_t(input.parent - source.nodes),
      input.has_matrix != 0, glm::make_mat4(input.matrix),
      {glm::make_vec3(input.translation), as_quaternion(glm::make_vec4(input.rotation)), glm::make_vec3(input.scale)},
      out.rest_weights.size(), count});
    if (count != 0) {
      if (count > max_keys - out.rest_weights.size()) utils::error{}("PF11 GLB '{}': too many default morph weights", id);
      const float* weights = input.weights != nullptr ? input.weights : mesh->weights;
      if (weights == nullptr) out.rest_weights.resize(out.rest_weights.size() + count, 0.0f);
      else out.rest_weights.insert(out.rest_weights.end(), weights, weights + count);
    }
  }

  for (size_t i = 0; i < source.skins_count; ++i) {
    const auto& input = source.skins[i];
    auto& output = out.skins.emplace_back();
    output.inverse_bind.resize(input.joints_count, glm::mat4(1.0f));
    if (input.inverse_bind_matrices != nullptr) {
      const auto values = unpack(input.inverse_bind_matrices, cgltf_type_mat4, input.joints_count, "inverse bind matrices", id);
      for (size_t j = 0; j < input.joints_count; ++j) output.inverse_bind[j] = glm::make_mat4(values.data() + j * 16);
    }
    for (size_t j = 0; j < input.joints_count; ++j) output.joints.push_back(uint32_t(input.joints[j] - source.nodes));
    out.declared_joints += input.joints_count;
  }

  std::vector<const cgltf_node*> stack;
  for (size_t i = scene->nodes_count; i > 0; --i) stack.push_back(scene->nodes[i - 1]);
  std::vector<bool> visited(source.nodes_count, false);
  size_t morph_budget = max_morph_vertices;
  while (!stack.empty()) {
    const auto* input = stack.back();
    stack.pop_back();
    const uint32_t index = static_cast<uint32_t>(input - source.nodes);
    if (visited[index]) utils::error{}("PF11 GLB '{}': scene repeats node {}", id, index);
    visited[index] = true;
    out.scene_order.push_back(index);
    if (input->has_mesh_gpu_instancing) {
      utils::error{}("PF11 GLB '{}': node {} needs GPU instancing", id, index);
    }
    if (input->mesh != nullptr) {
      for (size_t i = 0; i < input->mesh->primitives_count; ++i) {
        append_primitive(out, source, input->mesh->primitives[i], index, morph_budget, id);
      }
    }
    for (size_t i = input->children_count; i > 0; --i) stack.push_back(input->children[i - 1]);
  }
  if (out.indices.empty()) utils::error{}("PF11 GLB '{}': scene has no drawable triangles", id);
  for (const auto& part : out.primitives) {
    if (part.skin_index >= 0) {
      for (const auto joint : out.skins[size_t(part.skin_index)].joints) {
        if (!visited[joint]) utils::error{}("PF11 GLB '{}': node {} uses joint {} outside the scene", id, part.node_index, joint);
      }
    }
  }

  size_t remaining_keys = max_keys;
  for (size_t i = 0; i < source.animations_count; ++i) append_clip(out, source, source.animations[i], remaining_keys, id);
  return out;
}

void apply_track(const track& input, const float time, node_transform& pose, const std::span<float> weights) {
  const auto next = std::upper_bound(input.times.begin(), input.times.end(), time);
  const size_t hi = std::min(size_t(next - input.times.begin()), input.times.size() - 1);
  const size_t lo = next == input.times.end() || hi == 0 ? hi : hi - 1;
  const float factor = lo == hi || input.step ? 0.0f :
    (time - input.times[lo]) / (input.times[hi] - input.times[lo]);
  if (input.target == property::weights) {
    for (size_t i = 0; i < weights.size(); ++i) {
      weights[i] = std::lerp(input.weight_values[lo * weights.size() + i], input.weight_values[hi * weights.size() + i], factor);
    }
  } else if (input.target == property::rotation) {
    pose.rotation = glm::slerp(as_quaternion(input.values[lo]), as_quaternion(input.values[hi]), factor);
  } else {
    auto& result = input.target == property::translation ? pose.translation : pose.scale;
    result = glm::vec3(glm::mix(input.values[lo], input.values[hi], factor));
  }
}

} // namespace

void model::sample_pose(const uint32_t clip_number, const float time, const std::span<node_transform> locals,
                        const std::span<glm::mat4> matrices, const std::span<float> weights,
                        const std::span<const node_transform> sampled_trs) const {
  for (size_t i = 0; i < nodes.size(); ++i) locals[i] = nodes[i].rest;
  std::ranges::copy(rest_weights, weights.begin());
  if (clip_number != 0) {
    for (const auto& track : clips[clip_number - 1].tracks) {
      const auto& node = nodes[track.node_index];
      auto& local = locals[track.node_index];
      if (sampled_trs.empty() || track.step || track.target == property::weights) {
        apply_track(track, time, local, weights.subspan(node.morph_offset, node.morph_count));
      } else {
        const auto& sampled = sampled_trs[track.node_index];
        switch (track.target) {
          case property::translation: local.translation = sampled.translation; break;
          case property::rotation: local.rotation = glm::normalize(sampled.rotation); break;
          case property::scale: local.scale = sampled.scale; break;
          case property::weights: break;
        }
      }
    }
  }
  for (const auto index : scene_order) {
    const auto& pose = locals[index];
    const auto& node = nodes[index];
    const auto local = node.has_matrix ? node.matrix : glm::translate(glm::mat4(1.0f), pose.translation) *
      glm::mat4_cast(pose.rotation) * glm::scale(glm::mat4(1.0f), pose.scale);
    matrices[index] = node.parent < 0 ? local : matrices[size_t(node.parent)] * local;
  }
}

glm::mat3 model::checked_normal_matrix(const glm::mat4& transform, const uint32_t node_index,
                                       const pose_sample sample) const {
  const glm::mat3 linear(transform);
  const float determinant = glm::determinant(linear);
  const auto reject = [&] {
    const auto clip_name = sample.clip_number == 0 ? std::string_view("<rest>")
                                                   : std::string_view(clips[sample.clip_number - 1].name);
    utils::error{}("PF11 glTF '{}': clip '{}', node {} ('{}'), time {} s: singular or nonfinite normal transform (determinant {})",
                   id, clip_name, node_index, nodes[node_index].name, sample.time, determinant);
  };
  if (!std::isfinite(determinant) || determinant == 0.0f ||
      !finite(transform[0]) || !finite(transform[1]) || !finite(transform[2]) || !finite(transform[3])) reject();
  const auto normals = glm::transpose(glm::inverse(linear));
  if (!finite(normals[0]) || !finite(normals[1]) || !finite(normals[2])) reject();
  return normals;
}

void model::deform(const pose_sample sample, const std::span<const glm::mat4> matrices,
                   const std::span<const float> weights,
                   const std::span<vertex> output) const {
  struct joint_transform { glm::mat4 matrix; glm::mat3 normal; };
  std::vector<joint_transform> joints;
  int32_t active_skin = -1;
  for (const auto& part : primitives) {
    const auto& node = nodes[part.node_index];
    const auto part_weights = weights.subspan(node.morph_offset, node.morph_count);
    const auto& world = matrices[part.node_index];
    const bool skinned = part.skin_index >= 0;
    const auto world_normal = skinned ? glm::mat3(1.0f) : checked_normal_matrix(world, part.node_index, sample);
    if (skinned && part.skin_index != active_skin) {
      const auto& skin = skins[size_t(part.skin_index)];
      joints.resize(skin.joints.size());
      for (size_t j = 0; j < skin.joints.size(); ++j) {
        // The palette directly maps mesh-space vertices into scene space.
        const auto transform = matrices[skin.joints[j]] * skin.inverse_bind[j];
        joints[j] = {transform, checked_normal_matrix(transform, skin.joints[j], sample)};
      }
      active_skin = part.skin_index;
    }
    for (uint32_t i = 0; i < part.vertex_count; ++i) {
      const auto& input = vertices[part.first_vertex + i];
      auto position = glm::vec3(input.position);
      auto normal = glm::vec3(input.normal_material);
      for (size_t t = 0; t < part.targets.size(); ++t) {
        const auto& target = part.targets[t];
        if (part_weights[t] == 0.0f) continue;
        if (!target.positions.empty()) position += target.positions[i] * part_weights[t];
        if (!target.normals.empty()) normal += target.normals[i] * part_weights[t];
      }
      glm::vec4 world_position(0);
      glm::vec3 world_direction(0);
      if (skinned) {
        const auto& influence = part.influences[i];
        for (glm::length_t j = 0; j < 4; ++j) {
          if (influence.weights[j] == 0.0f) continue;
          const auto& joint = joints[influence.joints[j]];
          world_position += joint.matrix * glm::vec4(position, 1.0f) * influence.weights[j];
          world_direction += joint.normal * normal * influence.weights[j];
        }
      } else {
        world_position = world * glm::vec4(position, 1.0f);
        world_direction = world_normal * normal;
      }
      output[part.first_vertex + i] = {world_position, glm::vec4(world_direction, input.normal_material.w)};
    }
  }
}

bounds model::measure(const std::span<const vertex> pose) {
  const float inf = std::numeric_limits<float>::infinity();
  bounds result{glm::vec3(inf), glm::vec3(-inf)};
  for (const auto& v : pose) {
    const auto p = glm::vec3(v.position);
    if (!finite(p) || !finite(glm::vec3(v.normal_material))) utils::error{}("PF11 GLB: nonfinite deformed vertex");
    result.min = glm::min(result.min, p);
    result.max = glm::max(result.max, p);
  }
  return result;
}

namespace {

std::vector<uint8_t> read_asset(const demiurg::resource_interface& resource) {
  if (resource.raw_size == 0 || resource.raw_size > max_source_bytes) {
    utils::error{}("PF11 resource '{}': {} bytes outside [1, {}]", resource.id, resource.raw_size, max_source_bytes);
  }
  auto bytes = resource.module->load_binary(resource.path);
  if (bytes.size() != resource.raw_size) {
    utils::error{}("PF11 resource '{}': read {} bytes, expected {}", resource.id, bytes.size(), resource.raw_size);
  }
  return bytes;
}

std::filesystem::path external_path(const demiurg::resource_interface& owner, const char* uri) {
  std::string path(uri);
  path.resize(cgltf_decode_uri(path.data()));
  const std::filesystem::path relative(path);
  if (path.empty() || path.find_first_of(":?#\\") != std::string::npos || path.find('\0') != std::string::npos ||
      relative.has_root_path()) {
    utils::error{}("PF11 glTF '{}': URI '{}' needs a relative module path", owner.id, uri);
  }
  auto joined = (std::filesystem::path(owner.path).parent_path() / relative).lexically_normal();
  if (joined.empty() || *joined.begin() == "..") {
    utils::error{}("PF11 glTF '{}': URI '{}' escapes the module", owner.id, uri);
  }
  return joined;
}

struct gltf_group {
  std::string_view path;
  gltf_kind kind;
  std::vector<std::string_view> names;
};

template <typename T>
gltf_group index_group(const std::string_view path, const gltf_kind kind, const T* elements, const size_t count) {
  gltf_group result{path, kind, {}};
  result.names.reserve(count);
  for (size_t i = 0; i < count; ++i) {
    result.names.emplace_back(elements[i].name == nullptr ? "" : elements[i].name);
  }
  return result;
}

auto index_document(const cgltf_data& raw) {
  return std::array{
    index_group("scenes", gltf_kind::scene, raw.scenes, raw.scenes_count),
    index_group("nodes", gltf_kind::node, raw.nodes, raw.nodes_count),
    index_group("meshes", gltf_kind::mesh, raw.meshes, raw.meshes_count),
    index_group("materials", gltf_kind::material, raw.materials, raw.materials_count),
    index_group("textures", gltf_kind::texture, raw.textures, raw.textures_count),
    index_group("images", gltf_kind::image, raw.images, raw.images_count),
    index_group("samplers", gltf_kind::sampler, raw.samplers, raw.samplers_count),
    index_group("skins", gltf_kind::skin, raw.skins, raw.skins_count),
    index_group("animations", gltf_kind::animation, raw.animations, raw.animations_count),
    index_group("cameras", gltf_kind::camera, raw.cameras, raw.cameras_count),
    index_group("lights", gltf_kind::light, raw.lights, raw.lights_count),
    index_group("accessors", gltf_kind::accessor, raw.accessors, raw.accessors_count),
    index_group("bufferViews", gltf_kind::buffer_view, raw.buffer_views, raw.buffer_views_count),
    index_group("buffers", gltf_kind::buffer, raw.buffers, raw.buffers_count),
    index_group("variants", gltf_kind::material_variant, raw.variants, raw.variants_count)
  };
}

size_t named_index(const gltf_group& group, const std::string_view name, const std::string_view owner) {
  const auto found = name.empty() ? group.names.end() : std::ranges::find(group.names, name);
  if (found == group.names.end()) {
    utils::error{}("PF11 glTF '{}': '{}' has no element named '{}'", owner, group.path, name);
  }
  if (std::find(found + 1, group.names.end(), name) != group.names.end()) {
    utils::error{}("PF11 glTF '{}': '{}/{}' is ambiguous, use an index", owner, group.path, name);
  }
  return size_t(found - group.names.begin());
}

bool decimal(const std::string_view index) {
  return !index.empty() && std::ranges::all_of(index, [](const char c) { return c >= '0' && c <= '9'; });
}

size_t checked_index(const std::string_view value, const size_t count,
                     const std::string_view selector, const std::string_view owner) {
  size_t index = 0;
  const auto [end, ec] = std::from_chars(value.data(), value.data() + value.size(), index);
  if (ec != std::errc{} || end != value.data() + value.size() || index >= count) {
    utils::error{}("PF11 glTF '{}': selector '{}' needs an index in [0, {}), got '{}'", owner, selector, count, value);
  }
  return index;
}

} // namespace

binary_resource::binary_resource() {
  set_flag(demiurg::resource_flags::binary, true);
  set_flag(demiurg::resource_flags::warm_and_hot_same, true);
}

void binary_resource::load_cold(const utils::safe_handle_t&) {
  bytes = std::make_shared<const std::vector<uint8_t>>(read_asset(*this));
}

struct gltf_resource::source_data {
  std::vector<uint8_t> bytes;
  std::vector<asset_bytes> external_buffers;
  cgltf_options options{};
  std::unique_ptr<cgltf_data, decltype(&cgltf_free)> data{nullptr, &cgltf_free};
  decltype(index_document(std::declval<const cgltf_data&>())) groups;

  explicit source_data(const gltf_resource& resource) : bytes(read_asset(resource)) {
    options.type = resource.ext == "glb" ? cgltf_file_type_glb : cgltf_file_type_gltf;
    cgltf_data* raw = nullptr;
    const auto parsed = cgltf_parse(&options, bytes.data(), bytes.size(), &raw);
    if (parsed != cgltf_result_success) utils::error{}("PF11 glTF '{}': cgltf_parse status {}", resource.id, int(parsed));
    data.reset(raw);
    groups = index_document(*raw);
  }
};

gltf_resource::gltf_resource() {
  set_flag(demiurg::resource_flags::binary, true);
  set_flag(demiurg::resource_flags::warm_and_hot_same, true);
}

gltf_resource::~gltf_resource() = default;

const cgltf_data& gltf_resource::document() const {
  demiurg::resource_system::require_usable(*this, "PF11 glTF document");
  return *source_->data;
}

gltf_element gltf_resource::select(const std::string_view selector) const {
  const auto& raw = document();
  const auto slash = selector.find('/');
  const auto group = std::ranges::find(source_->groups, selector.substr(0, slash), &gltf_group::path);
  if (slash == std::string_view::npos || group == source_->groups.end()) {
    utils::error{}("PF11 glTF '{}': unknown selector '{}'", id, selector);
  }

  const auto key = selector.substr(slash + 1);
  constexpr std::string_view primitive_path = "/primitives/";
  const auto primitive = group->kind == gltf_kind::mesh ? key.rfind(primitive_path) : std::string_view::npos;
  const auto element = key.substr(0, primitive);
  const auto index = decimal(element) ? checked_index(element, group->names.size(), selector, id)
                                       : named_index(*group, element, id);
  if (primitive == std::string_view::npos) return {group->kind, index};

  const auto number = key.substr(primitive + primitive_path.size());
  return {gltf_kind::primitive, index, checked_index(number, raw.meshes[index].primitives_count, selector, id)};
}

gltf_element gltf_resource::named_animation(const std::string_view name) const {
  document();
  const auto group = std::ranges::find(source_->groups, gltf_kind::animation, &gltf_group::kind);
  return {gltf_kind::animation, named_index(*group, name, id)};
}

gltf_part_resource::gltf_part_resource() {
  set_flag(demiurg::resource_flags::warm_and_hot_same, true);
}

const gltf_resource& gltf_part_resource::owner() const {
  demiurg::resource_system::require_usable(*this, "PF11 glTF part");
  if (dependencies.empty() || !dependencies.front()->is_type(utils::type_id<gltf_resource>())) {
    utils::error{}("PF11 glTF part '{}': missing glTF owner", id);
  }
  const auto& document = static_cast<const gltf_resource&>(*dependencies.front());
  demiurg::resource_system::require_usable(document, "PF11 glTF part owner");
  return document;
}

void gltf_resource::prepare_dependencies(const demiurg::resource_system& registry) {
  if (source_ || !external_.empty()) return;
  auto source = std::make_unique<source_data>(*this);
  const auto& raw = *source->data;
  decltype(external_) external;
  std::vector<demiurg::resource_interface*> dependencies;
  const auto bind = [&](const char* uri, const bool image) {
    const auto path = external_path(*this, uri).generic_string();
    const auto [stem, extension] = demiurg::split_resource_file_path(path);
    auto* resource = registry.get(path);
    if (resource == nullptr && !extension.empty()) resource = registry.get(stem);
    if (resource == nullptr) {
      utils::error{}("PF11 glTF '{}': URI '{}' has no resource at '{}' or '{}'", id, uri, path, stem);
    }
    const auto format = resource->ext;
    const bool compatible = image ? format == "png" : format == "bin" || format == "glbin" || format == "glbuf";
    if (!resource->is_type(utils::type_id<binary_resource>()) || !compatible) {
      utils::error{}("PF11 glTF '{}': URI '{}' resolved to '{}' with extension '{}', expected {}",
                     id, uri, resource->id, format, image ? "a PNG image" : "a binary buffer");
    }
    external.try_emplace(uri, registry.handle(resource->id));
    if (std::ranges::find(dependencies, resource) == dependencies.end()) dependencies.push_back(resource);
  };
  for (size_t i = 0; i < raw.buffers_count; ++i) {
    const char* uri = raw.buffers[i].uri;
    if (uri != nullptr && !std::string_view(uri).starts_with("data:")) bind(uri, false);
  }
  for (size_t i = 0; i < raw.images_count; ++i) {
    if (raw.images[i].uri != nullptr) bind(raw.images[i].uri, true);
  }
  for (auto* dependency : dependencies) add_dependency(dependency);
  external_ = std::move(external);
  source_ = std::move(source);
}

void gltf_resource::load_cold(const utils::safe_handle_t&) {
  auto source = source_ ? std::move(source_) : std::make_unique<source_data>(*this);
  auto& raw = *source->data;
  for (size_t i = 0; i < raw.buffers_count; ++i) {
    auto& buffer = raw.buffers[i];
    if (buffer.size > max_source_bytes) {
      utils::error{}("PF11 glTF '{}': buffer {} has {} bytes, limit is {}", id, i, buffer.size, max_source_bytes);
    }
    if (buffer.uri == nullptr || std::string_view(buffer.uri).starts_with("data:")) continue;
    const auto bytes = external_bytes(external_, id, buffer.uri);
    if (bytes->size() < buffer.size) {
      utils::error{}("PF11 glTF '{}': buffer '{}' has {} bytes, expected at least {}", id, buffer.uri, bytes->size(), buffer.size);
    }
    buffer.data = const_cast<uint8_t*>(bytes->data());
    buffer.data_free_method = cgltf_data_free_method_none;
    source->external_buffers.push_back(bytes);
  }
  const auto loaded = cgltf_load_buffers(&source->options, &raw, nullptr);
  if (loaded != cgltf_result_success) utils::error{}("PF11 glTF '{}': cgltf_load_buffers status {}", id, int(loaded));
  for (size_t i = 0; i < raw.buffers_count; ++i) {
    if (raw.buffers[i].data == nullptr) utils::error{}("PF11 glTF '{}': buffer {} has no data", id, i);
  }
  const auto valid = cgltf_validate(&raw);
  if (valid != cgltf_result_success) utils::error{}("PF11 glTF '{}': cgltf_validate status {}", id, int(valid));
  content = import_model(raw, id, external_);
  source_ = std::move(source);
}

void gltf_resource::unload_warm(const utils::safe_handle_t&) {
  content = {};
  source_.reset();
}

} // namespace devils_engine::pf11
