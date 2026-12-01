#include <devils_engine/utils/log.h>

#include "viewer.h"
#include "model_asset.h"
#include "pose_player.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <memory>
#include <string_view>
#include <vector>

#include <glm/gtc/matrix_transform.hpp>
#include <png.h>

#include <devils_engine/input/core.h>
#include <devils_engine/input/events.h>
#include <devils_engine/painter/assets_base.h>
#include <devils_engine/painter/auxiliary.h>
#include <devils_engine/painter/frame_readback.h>
#include <devils_engine/painter/gpu_timing.h>
#include <devils_engine/painter/graphics_base.h>
#include <devils_engine/painter/image_file.h>
#include <devils_engine/painter/system_info.h>
#include <devils_engine/painter/vulkan_header.h>
#include <devils_engine/playground/frame_pacer.h>
#include <devils_engine/playground/free_camera.h>
#include <devils_engine/playground/render_resources.h>
#include <devils_engine/utils/core.h>

namespace devils_engine::pf11 {
namespace {

struct gpu_owner {
  painter::created_instance instance{};
  VkSurfaceKHR surface = VK_NULL_HANDLE;
  painter::created_device device{};

  ~gpu_owner() {
    if (device.device) vk::Device(device.device).destroy();
    if (surface) vk::Instance(instance.instance).destroy(surface);
    painter::destroy_debug_messenger(instance.instance, instance.messenger);
    if (instance.instance) vk::Instance(instance.instance).destroy();
  }
};

struct gpu_idle {
  VkDevice device;
  ~gpu_idle() { VULKAN_HPP_DEFAULT_DISPATCHER.vkDeviceWaitIdle(device); }
};

struct camera_uniform {
  glm::mat4 view_projection;
  glm::vec4 eye;
};

static_assert(sizeof(vertex) == 32 && sizeof(material) == 64 && sizeof(camera_uniform) == 80);

struct decoded_image {
  uint32_t width;
  uint32_t height;
  std::vector<uint8_t> pixels;
};

decoded_image decode_png(const std::vector<uint8_t>& encoded, const size_t index) {
  struct png_reader {
    png_image image{};
    ~png_reader() { png_image_free(&image); }
  } reader;
  auto& png = reader.image;
  png.version = PNG_IMAGE_VERSION;
  if (!png_image_begin_read_from_memory(&png, encoded.data(), encoded.size())) {
    utils::error{}("PF11 image {}: {}", index, png.message);
  }
  if (png.width == 0 || png.height == 0 || png.width > 4096 || png.height > 4096) {
    utils::error{}("PF11 image {}: {}x{} exceeds the 4096-pixel input limit", index, png.width, png.height);
  }
  png.format = PNG_FORMAT_RGBA;
  decoded_image src{png.width, png.height, std::vector<uint8_t>(PNG_IMAGE_SIZE(png))};
  if (!png_image_finish_read(&png, nullptr, src.pixels.data(), 0, nullptr)) {
    utils::error{}("PF11 image {}: {}", index, png.message);
  }
  constexpr uint32_t texture_limit = 1024;
  const uint32_t scale = (std::max(src.width, src.height) + texture_limit - 1) / texture_limit;
  if (scale == 1) return src;

  const uint32_t width = std::max(1u, src.width / scale);
  const uint32_t height = std::max(1u, src.height / scale);
  decoded_image preview{width, height, std::vector<uint8_t>(size_t(width) * height * 4)};
  for (uint32_t y = 0; y < height; ++y) {
    for (uint32_t x = 0; x < width; ++x) {
      const uint32_t x0 = x * src.width / width;
      const uint32_t x1 = (x + 1) * src.width / width;
      const uint32_t y0 = y * src.height / height;
      const uint32_t y1 = (y + 1) * src.height / height;
      std::array<uint32_t, 4> sum{};
      for (uint32_t sy = y0; sy < y1; ++sy) {
        for (uint32_t sx = x0; sx < x1; ++sx) {
          const auto* pixel = src.pixels.data() + (size_t(sy) * src.width + sx) * 4;
          for (size_t c = 0; c < sum.size(); ++c) sum[c] += pixel[c];
        }
      }
      auto* pixel = preview.pixels.data() + (size_t(y) * width + x) * 4;
      const uint32_t samples = (x1 - x0) * (y1 - y0);
      for (size_t c = 0; c < sum.size(); ++c) pixel[c] = uint8_t((sum[c] + samples / 2) / samples);
    }
  }
  return preview;
}

void upload_images(const model& asset, painter::graphics_base& graphics, painter::assets_base& assets) {
  const auto slot = graphics.find_descriptor("model_textures");
  if (slot == painter::invalid_resource_slot) utils::error{}("PF11 graph: missing descriptor 'model_textures'");
  const auto& descriptor = graphics.descriptors[slot];
  if (descriptor.texture_count != max_images) utils::error{}("PF11 descriptor requires {} image slots", max_images);

  assets.create_default_texture();
  std::array<vk::DescriptorImageInfo, max_images> images;
  images.fill(vk::DescriptorImageInfo({}, assets.default_texture_view(), vk::ImageLayout::eShaderReadOnlyOptimal));
  size_t uploaded = 0;
  for (size_t i = 0; i < asset.images.size(); ++i) {
    const auto image = decode_png(*asset.images[i], i);
    const auto handle = assets.register_texture_storage("pf11.image." + std::to_string(i));
    assets.create_texture_storage(handle, {{image.width, image.height, 1}, VK_FORMAT_R8G8B8A8_UNORM});
    assets.populate_texture_storage(handle, image.pixels);
    assets.mark_ready_texture_slot(handle);
    images[i].imageView = assets.texture_slots[handle].view;
    uploaded += image.pixels.size();
  }
  for (const auto set : descriptor.sets) {
    if (set == VK_NULL_HANDLE) continue;
    const vk::WriteDescriptorSet write(set, 0, 0, images.size(), vk::DescriptorType::eSampledImage, images.data());
    vk::Device(graphics.device).updateDescriptorSets(write, nullptr);
  }
  utils::info("PF11 uploaded {} PNG images ({} MiB RGBA8 preview)", asset.images.size(), uploaded / (1024 * 1024));
}

void key_callback(GLFWwindow*, int, const int scancode, const int action, int) noexcept {
  input::events::update_key(scancode, action);
}

void bind_controls(GLFWwindow* window) {
  input::events::init();
  input::events::clear_bindings();
  constexpr std::array controls{
    std::pair{"left", "key_a"}, std::pair{"right", "key_d"}, std::pair{"up", "key_w"},
    std::pair{"down", "key_s"}, std::pair{"closer", "key_q"}, std::pair{"farther", "key_e"},
    std::pair{"pause", "space"}, std::pair{"exit", "escape"}};
  for (const auto& [action, canonical] : controls) {
    const auto [key, scan] = input::key_from_canonical(canonical);
    if (key < 0 || scan < 0) utils::error{}("PF11: could not bind '{}' to '{}'", action, canonical);
    input::events::set_key(action, scan, key);
  }
  input::set_window_callback(window, &key_callback);
}

float axis(const std::string_view positive, const std::string_view negative) {
  return float(input::events::is_pressed(positive)) - float(input::events::is_pressed(negative));
}

void write_frame(const auto& frame, const void* data, const size_t bytes, const std::string_view name) {
  if (frame.mapped == nullptr || bytes > frame.sub.size) {
    utils::error{}("PF11 frame resource '{}': {} bytes exceeds mapped capacity {}", name, bytes, frame.sub.size);
  }
  std::memcpy(static_cast<char*>(frame.mapped) + frame.sub.offset, data, bytes);
}

uint32_t resource_id(const painter::graphics_base& graphics, const std::string_view name) {
  const auto found = graphics.find_resource(name);
  if (found == painter::invalid_resource_slot) utils::error{}("PF11 graph: missing resource '{}'", name);
  return found;
}

template <typename T>
std::span<const uint8_t> bytes(const std::vector<T>& values) {
  return {reinterpret_cast<const uint8_t*>(values.data()), values.size() * sizeof(T)};
}

struct skinning_vertex {
  vertex base;
  skin_vertex influence;
  glm::uvec4 motion;  // Palette base, first delta, morph count, first weight.
};

struct skinning_delta { glm::vec4 position; glm::vec4 normal; };
static_assert(sizeof(skinning_vertex) == 80 && sizeof(skinning_delta) == 32 && sizeof(glm::vec4) == 16);

constexpr uint32_t palette_stride = 7;  // Four position columns and three normal columns.

struct skinning_data {
  struct joint { uint32_t node; glm::mat4 inverse_bind; };
  std::vector<joint> joints;
  std::vector<glm::vec4> pose;
  std::vector<skinning_vertex> vertices;
  std::vector<skinning_delta> deltas;

  void build(const model& asset) {
    std::vector<uint32_t> skins(asset.skins.size(), UINT32_MAX);
    std::vector<uint32_t> nodes(asset.nodes.size(), UINT32_MAX);
    for (const auto& part : asset.primitives) {
      if (part.skin_index < 0) {
        auto& offset = nodes[part.node_index];
        if (offset != UINT32_MAX) continue;
        offset = uint32_t(joints.size()) * palette_stride;
        joints.push_back({part.node_index, glm::mat4(1)});
      } else {
        auto& offset = skins[size_t(part.skin_index)];
        if (offset != UINT32_MAX) continue;
        offset = uint32_t(joints.size()) * palette_stride;
        const auto& skin = asset.skins[size_t(part.skin_index)];
        for (size_t i = 0; i < skin.joints.size(); ++i) joints.push_back({skin.joints[i], skin.inverse_bind[i]});
      }
    }
    const size_t palette_columns = joints.size() * palette_stride;
    pose.resize(palette_columns + (asset.rest_weights.size() + 3) / 4, glm::vec4(0));
    vertices.reserve(asset.vertices.size());
    for (const auto& part : asset.primitives) {
      const bool rigid = part.skin_index < 0;
      const auto palette = rigid ? nodes[part.node_index] : skins[size_t(part.skin_index)];
      const auto first_weight = uint32_t(palette_columns * 4 + asset.nodes[part.node_index].morph_offset);
      for (uint32_t i = 0; i < part.vertex_count; ++i) {
        const auto influence = rigid ? skin_vertex{glm::uvec4(0), glm::vec4(1, 0, 0, 0)} : part.influences[i];
        vertices.push_back({asset.vertices[part.first_vertex + i], influence,
                            {palette, uint32_t(deltas.size()), uint32_t(part.targets.size()), first_weight}});
        for (const auto& target : part.targets) {
          const auto position = target.positions.empty() ? glm::vec3(0) : target.positions[i];
          const auto normal = target.normals.empty() ? glm::vec3(0) : target.normals[i];
          deltas.push_back({glm::vec4(position, 0), glm::vec4(normal, 0)});
        }
      }
    }
  }

  void update(const model& asset, const pose_sample sample, const std::span<const glm::mat4> matrices,
              const std::span<const float> weights) {
    for (size_t i = 0; i < joints.size(); ++i) {
      const auto& joint = joints[i];
      const auto transform = matrices[joint.node] * joint.inverse_bind;
      const auto normal = asset.checked_normal_matrix(transform, joint.node, sample);
      auto* out = pose.data() + i * palette_stride;
      for (int column = 0; column < 4; ++column) out[column] = transform[column];
      for (int column = 0; column < 3; ++column) out[4 + column] = glm::vec4(normal[column], 0);
    }
    const size_t first_weight = joints.size() * palette_stride;
    for (size_t i = 0; i < weights.size(); ++i) pose[first_weight + i / 4][glm::length_t(i % 4)] = weights[i];
  }
};

void set_buffer_size(auto& config, const std::string_view name, const size_t size) {
  const auto index = config.find_constant_value(name);
  if (index == painter::invalid_resource_slot || size > UINT32_MAX) {
    utils::error{}("PF11 graph: invalid size {} for constant '{}'", size, name);
  }
  auto& value = config.constant_values[index];
  value.value = value.current_value = {uint32_t(std::max(size, size_t(16))), 0, 0};
}

using profile_clock = std::chrono::steady_clock;

void report_samples(const std::string_view label, std::vector<double>& samples) {
  if (samples.empty()) return;
  std::ranges::sort(samples);
  const auto percentile = [&](double fraction) {
    return samples[size_t(std::ceil(fraction * double(samples.size()))) - 1];
  };
  utils::info("PF11 profile {} ms ({} samples): p50 {:.4f}, p95 {:.4f}",
              label, samples.size(), percentile(0.5), percentile(0.95));
}

} // namespace

int run_viewer(const model& asset, const view_options& options) {
  std::vector<node_transform> locals(asset.nodes.size());
  std::vector<glm::mat4> matrices(asset.nodes.size(), glm::mat4(1.0f));
  std::vector<float> weights(asset.rest_weights.size());
  std::vector<vertex> pose(asset.vertices.size());
  asset.sample_pose(0, 0.0f, locals, matrices, weights);
  asset.deform({0, 0.0f}, matrices, weights, pose);
  const auto rest = model::measure(pose);
  const glm::vec3 center = (rest.min + rest.max) * 0.5f;
  const float radius = glm::length(rest.max - rest.min) * 0.5f;
  if (!std::isfinite(radius) || radius <= 0.001f) utils::error{}("PF11 model bound has invalid radius {}", radius);
  const bool gpu_skinning = options.skinning == skinning_mode::gpu;
  skinning_data skinning;
  if (gpu_skinning) {
    skinning.build(asset);
    std::vector<vertex>().swap(pose);
  }
  const size_t animation_bytes = gpu_skinning ? bytes(skinning.pose).size() : bytes(pose).size();
  const size_t static_skinning_bytes = bytes(skinning.vertices).size() + bytes(skinning.deltas).size();

  input::init input_runtime(nullptr);
  const std::unique_ptr<GLFWwindow, decltype(&input::destroy)> window(
    input::create_window(1100, 850, "PF11 — " + options.title), &input::destroy);
  if (!window) utils::error{}("PF11 could not open a window");
  bind_controls(window.get());

  gpu_owner gpu;
  gpu.instance = painter::create_instance({.app_name = "PF11 GLB asset", .validation = options.validation});
  const auto surface_result = input::create_window_surface(gpu.instance.instance, window.get(), nullptr, &gpu.surface);
  if (surface_result != VK_SUCCESS) utils::error{}("PF11 Vulkan surface creation returned {}", surface_result);
  painter::system_info system(gpu.instance.instance);
  system.check_devices_surface_capability(gpu.surface);
  const auto physical = system.choose_physical_device();
  const auto device_properties = vk::PhysicalDevice(physical.handle).getProperties();
  gpu.device = painter::create_device(gpu.instance.instance, physical, true, "PF11");

  playground::render_resources resources(PF11_RESOURCE_ROOT);
  painter::graphics_base graphics(gpu.instance.instance, gpu.device.device, physical.handle,
                                 painter::presentation_engine_type::main);
  graphics.create_allocator();
  graphics.create_command_pool(gpu.device.queues.graphics);
  graphics.create_descriptor_pool();
  graphics.set_startup_graph("pf11_model");
  auto config = resources.prepare(graphics);
  set_buffer_size(config, "pose_bytes", animation_bytes);
  set_buffer_size(config, "skin_vertex_bytes", bytes(skinning.vertices).size());
  set_buffer_size(config, "morph_delta_bytes", bytes(skinning.deltas).size());
  if (graphics.commit_parsed_resources(config) != 0) utils::error{}("PF11 could not commit render graph");
  auto [width, height] = input::framebuffer_size(window.get());
  graphics.set_surface(gpu.surface, width, height);
  graphics.resize_viewport(width, height);
  graphics.populate_constant_default_values();
  const auto graph = graphics.find_render_graph("pf11_model");
  if (graph == painter::invalid_resource_slot) utils::error{}("PF11 graph 'pf11_model' is missing");
  graphics.change_render_graph(graph);

  painter::assets_base assets(gpu.device.device, physical.handle);
  std::optional<painter::gpu_timestamp_profiler> gpu_profiler;
  const gpu_idle wait_before_destroy{gpu.device.device};
  assets.create_fence();
  assets.create_allocator(gpu.instance.instance);
  assets.create_command_buffer(gpu.device.queues.transfer, gpu.device.queues.graphics);
  assets.set_graphics_base(&graphics);
  upload_images(asset, graphics, assets);
  const auto mesh = assets.register_buffer_storage("pf11.model");
  const auto index_count = static_cast<uint32_t>(asset.indices.size());
  assets.create_buffer_storage(mesh, {"model_geometry", static_cast<uint32_t>(asset.vertices.size()), index_count});
  assets.populate_buffer_storage(mesh, bytes(asset.texcoords), bytes(asset.indices));
  assets.mark_ready_buffer_slot(mesh);
  const auto group = graphics.find_draw_group("model_draw_group");
  if (group == painter::invalid_resource_slot) utils::error{}("PF11 graph: missing draw group 'model_draw_group'");
  const auto pair = graphics.register_pair(group, mesh, 1);
  const auto camera = resource_id(graphics, "camera_data");
  const auto poses = resource_id(graphics, "pose_data");
  const auto materials = resource_id(graphics, "material_data");
  if (gpu_skinning) {
    const auto base = resource_id(graphics, "skin_vertices");
    write_frame(graphics.get_current_buffer_resource_frame(base), skinning.vertices.data(),
                bytes(skinning.vertices).size(), "skin_vertices");
    if (!skinning.deltas.empty()) {
      const auto deltas = resource_id(graphics, "morph_deltas");
      write_frame(graphics.get_current_buffer_resource_frame(deltas), skinning.deltas.data(),
                  bytes(skinning.deltas).size(), "morph_deltas");
    }
    std::vector<skinning_vertex>().swap(skinning.vertices);
    std::vector<skinning_delta>().swap(skinning.deltas);
  }

  painter::graphics_ctx context;
  context.base = &graphics;
  context.assets = &assets;
  if (options.profile) {
    auto& profiler = gpu_profiler.emplace(graphics, false);
    context.set_gpu_profiler(&profiler);
    if (!profiler.available()) utils::info("PF11 profile: GPU timestamps unavailable");
  }
  painter::frame_readback capture;
  if (!options.dump.empty() && !capture.bind(graphics)) utils::error{}("PF11 graph lacks frame readback");

  playground::frame_pacer pacer(60);
  auto previous = std::chrono::steady_clock::now();
  float yaw = 0.35f;
  float pitch = 0.13f;
  float zoom = 1.0f;
  float time = 0.0f;
  bool paused = false;
  bool pause_held = false;
  uint32_t frames = 0;
  const float duration = options.clip == 0 ? 0.0f : asset.clips[options.clip - 1].duration;
  pose_player player(asset, options.clip);
  const VkDrawIndexedIndirectCommand draw{index_count, 1, 0, 0, 0};
  const glm::vec4 instance(0, 0, 0, gpu_skinning ? 1.0f : 0.0f);
  const uint32_t warmup = std::min(30u, options.frames / 4);
  std::vector<double> sample_ms, prepare_ms, write_ms, scene_ms;
  utils::info("PF11 controls: WASD orbit, Q/E zoom, Space pause, Escape exit");
  while (!input::should_close(window.get())) {
    input::poll_events();
    const auto now = std::chrono::steady_clock::now();
    const float dt = std::min(std::chrono::duration<float>(now - previous).count(), 0.1f);
    previous = now;
    input::events::update(size_t(dt * 1'000'000.0f));
    if (input::events::is_pressed("exit")) break;
    const bool pause_down = input::events::is_pressed("pause");
    if (pause_down && !pause_held) paused = !paused;
    pause_held = pause_down;
    yaw += dt * axis("right", "left");
    pitch = std::clamp(pitch + dt * axis("up", "down"), -1.4f, 1.4f);
    zoom = std::clamp(zoom * std::exp(dt * axis("farther", "closer")), 0.35f, 3.0f);

    const auto [next_width, next_height] = input::framebuffer_size(window.get());
    if (next_width == 0 || next_height == 0) { pacer.wait(); continue; }
    if (next_width != width || next_height != height || graphics.presentable_state_waiting_host_event()) {
      vk::Device(gpu.device.device).waitIdle();
      width = next_width;
      height = next_height;
      graphics.resize_viewport(width, height);
    }
    if (!graphics.can_draw()) { pacer.wait(); continue; }
    if (!options.dump.empty() && frames + 1 == options.frames && !capture.busy() && !capture.request()) {
      utils::error{}("PF11 could not request a frame capture");
    }
    capture.before_frame(graphics);
    graphics.prepare_frame();
    if (!graphics.can_draw()) { pacer.wait(); continue; }
    bool captured = false;
    if (capture.busy()) {
      painter::captured_frame frame;
      const auto status = capture.collect(graphics, frame);
      if (status == painter::frame_readback::status::lost) utils::error{}("PF11 capture was lost during resize");
      if (status == painter::frame_readback::status::ready) {
        const auto saved = painter::write_image_file(options.dump, {frame.width, frame.height, frame.bgra, frame.pixels});
        if (!saved) utils::error{}("PF11 capture '{}': {}", options.dump, saved.error());
        utils::info("PF11 wrote {}x{} frame to '{}'", frame.width, frame.height, options.dump);
        captured = true;
      }
    }

    const float aspect = float(width) / float(height);
    const glm::vec3 direction(std::cos(pitch) * std::sin(yaw), std::sin(pitch), std::cos(pitch) * std::cos(yaw));
    const auto eye = center + direction * (radius * 2.75f * zoom / std::min(1.0f, aspect));
    const auto projection = playground::infinite_reverse_z_projection(0.8f, aspect, radius * 0.01f);
    const camera_uniform uniform{projection * glm::lookAt(eye, center, glm::vec3(0, 1, 0)), glm::vec4(eye, 1.0f)};
    const bool measuring = options.profile && frames >= warmup;
    const auto start = measuring ? profile_clock::now() : profile_clock::time_point{};
    const float playback_time = options.profile && duration > 0.0f ? std::fmod(float(frames) / 60.0f, duration) : time;
    const pose_sample sample{options.clip, std::min(options.fixed_time.value_or(playback_time), duration)};
    player.sample(sample.time, matrices, weights);
    const auto sampled = measuring ? profile_clock::now() : profile_clock::time_point{};
    if (gpu_skinning) skinning.update(asset, sample, matrices, weights);
    else asset.deform(sample, matrices, weights, pose);
    const auto prepared = measuring ? profile_clock::now() : profile_clock::time_point{};
    const auto frame_pose = gpu_skinning ? bytes(skinning.pose) : bytes(pose);
    write_frame(graphics.get_current_buffer_resource_frame(poses), frame_pose.data(), frame_pose.size(), "pose_data");
    if (measuring) {
      using milliseconds = std::chrono::duration<double, std::milli>;
      const auto written = profile_clock::now();
      sample_ms.push_back(milliseconds(sampled - start).count());
      prepare_ms.push_back(milliseconds(prepared - sampled).count());
      write_ms.push_back(milliseconds(written - prepared).count());
    }
    write_frame(graphics.get_current_buffer_resource_frame(camera), &uniform, sizeof(uniform), "camera_data");
    write_frame(graphics.get_current_buffer_resource_frame(materials), asset.materials.data(), bytes(asset.materials).size(), "material_data");
    write_frame(graphics.get_current_instance_resource_frame(pair), &instance, sizeof(instance), "model instance");
    write_frame(graphics.get_current_indirect_resource_frame(pair), &draw, sizeof(draw), "model indirect draw");

    graphics.update_event();
    context.prepare();
    if (gpu_profiler && gpu_profiler->has_results() && frames >= warmup + graphics.frames_in_flight()) {
      const auto timings = gpu_profiler->passes();
      const auto scene = std::ranges::find(timings, "model_scene", &painter::gpu_pass_timing::name);
      if (scene != timings.end()) scene_ms.push_back(scene->milliseconds);
    }
    context.draw();
    graphics.submit_frame();
    capture.after_submit(graphics);
    ++frames;
    if (!paused && duration > 0.0f) time = std::fmod(time + dt, duration);
    if (captured || (options.dump.empty() && frames == options.frames)) break;
    pacer.wait();
  }
  if (options.profile) {
    utils::info("PF11 profile {} on '{}' at {}x{}: {} animation bytes/frame, {} static skinning bytes, {} warmup frames",
                gpu_skinning ? "gpu" : "cpu", device_properties.deviceName.data(), width, height,
                animation_bytes, static_skinning_bytes, warmup);
    report_samples("CPU pose", sample_ms);
    report_samples(gpu_skinning ? "CPU palette" : "CPU deform", prepare_ms);
    report_samples("CPU animation-buffer write", write_ms);
    report_samples("GPU model_scene", scene_ms);
  }
  utils::info("PF11 rendered {} frames", frames);
  return 0;
}

} // namespace devils_engine::pf11
