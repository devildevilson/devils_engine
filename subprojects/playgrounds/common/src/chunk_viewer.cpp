#include "devils_engine/utils/log.h"
#include "devils_engine/utils/platform.h"
#include "devils_engine/playground/chunk_viewer.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
#include <unordered_set>

#include <glm/detail/type_half.hpp>
#include <glm/geometric.hpp>
#include <glm/mat4x4.hpp>
#include <glm/trigonometric.hpp>

#include "devils_engine/input/core.h"
#include "devils_engine/input/events.h"
#include "devils_engine/painter/assets_base.h"
#include "devils_engine/painter/auxiliary.h"
#include "devils_engine/painter/frame_readback.h"
#include "devils_engine/painter/gpu_timing.h"
#include "devils_engine/painter/graphics_base.h"
#include "devils_engine/painter/image_file.h"
#include "devils_engine/painter/makers.h"
#include "devils_engine/painter/system_info.h"
#include "devils_engine/painter/vulkan_header.h"
#include "devils_engine/playground/frame_pacer.h"
#include "devils_engine/playground/render_resources.h"
#include "devils_engine/playground/free_camera.h"
#include "devils_engine/playground/visage_overlay.h"
#include "devils_engine/utils/core.h"
#include "devils_engine/utils/fileio.h"

using namespace devils_engine;

namespace devils_engine::gn03 {
namespace {

uint32_t pending_width = 1280;
uint32_t pending_height = 720;
bool resize_pending = false;
int32_t escape_key = -1;

// ЗАМЕР КАДРА ПО ФАЗАМ.
//
// Существует ради утверждения, которое иначе проверить нечем: «на ускорении кадры просаживаются».
// Просадка — это не средняя цена кадра, а ХУДШИЙ кадр: средняя цена говорит, сколько стоит полёт, а
// худший кадр — то, что видно глазом. Поэтому считается и то, и другое, и отдельно — сколько кадров
// вышло за бюджет шестидесяти в секунду.
//
// Фазы разделены так, чтобы каждая отвечала на СВОЙ вопрос: работа окна чанков, выгрузка, вставка,
// заливка арены, таблица смещений, сущности, оверлей и подача кадра устройству. Одно число «кадр
// стоит N» не отвечает ни на один из них — ровно та же ошибка, из-за которой у PF03 метрику
// подкручивали в обе стороны без толку.
enum class frame_phase : size_t { window, evict, insert, upload, offsets, props, overlay, submit, whole, count };

constexpr std::array<const char*, size_t(frame_phase::count)> phase_names{
  {"window", "evict", "insert", "upload", "offsets", "props", "overlay", "submit", "frame"}};

struct frame_profile {
  std::array<double, size_t(frame_phase::count)> total{};
  std::array<double, size_t(frame_phase::count)> worst{};
  size_t frames = 0;
  size_t over_budget = 0;
  size_t evicted_chunks = 0;
  size_t inserted_chunks = 0;
  size_t zeroed_vertices = 0;
  size_t uploaded_vertices = 0;
  size_t worst_upload_vertices = 0;
  size_t chunk_steps = 0;
  size_t held_frames = 0; // кадры, когда гарантия держала камеру у границы недостроенного чанка
  size_t holes_at_worst = 0;
  size_t drawn_at_worst = 0;
  double worst_frame = 0.0;
  // РАСПРЕДЕЛЕНИЕ, а не только среднее с худшим: просадка — это доля кадров, а не одно число.
  // Ведра по 4 мс, последнее — «дороже 32 мс», то есть меньше тридцати кадров в секунду.
  std::array<size_t, 9> buckets{};
  // Состояние арены и очереди на последнем кадре: рывки от неё начинаются не сразу, а когда она
  // заполнится, поэтому судить о ней по началу полёта нельзя.
  size_t final_used = 0;
  size_t final_holes = 0;
  size_t final_drawn = 0;
  size_t final_postponed = 0;
  size_t rejections = 0;
  // Отсечение по пирамиде видимости: сколько чанков окна вообще видно. Число нужно рядом с ценой
  // пасса, иначе «отсечение помогло» останется утверждением без величины.
  size_t live_rows = 0;
  size_t visible_rows = 0;

  void count(const double milliseconds) {
    const size_t bucket = std::min(size_t(milliseconds / 4.0), buckets.size() - 1);
    buckets[bucket] += 1;
  }

  void add(const frame_phase phase, const double milliseconds) {
    const size_t index = size_t(phase);
    total[index] += milliseconds;
    worst[index] = std::max(worst[index], milliseconds);
  }

  void report() const {
    if (frames == 0) {
      return;
    }
    utils::info("GN03 frames: {} drawn, {} over the 16.6 ms budget; worst frame {:.2f} ms", frames,
                over_budget, worst_frame);
    for (size_t i = 0; i < total.size(); ++i) {
      utils::info("GN03 frame phase {:>8}: {:.3f} ms average, {:.2f} ms worst", phase_names[i],
                  total[i] / double(frames), worst[i]);
    }
    utils::info("GN03 frames: {} chunk steps, {} chunks evicted, {} inserted; {} vertices zeroed and {} "
                "uploaded ({:.1f} MiB), worst single frame uploaded {} ({:.2f} MiB)",
                chunk_steps, evicted_chunks, inserted_chunks, zeroed_vertices, uploaded_vertices,
                double(uploaded_vertices * sizeof(gpu_vertex)) / (1024.0 * 1024.0), worst_upload_vertices,
                double(worst_upload_vertices * sizeof(gpu_vertex)) / (1024.0 * 1024.0));
    utils::info("GN03 frames: at the worst frame the arena drew {} vertices of which {} were holes",
                drawn_at_worst, holes_at_worst);
    utils::info("GN03 frames: the guard held the camera {} of {} frames", held_frames, frames);
    std::string spread;
    for (size_t i = 0; i < buckets.size(); ++i) {
      if (buckets[i] == 0) {
        continue;
      }
      spread += std::format("{}{}{} ms: {}", spread.empty() ? "" : ", ", i * 4,
                            i + 1 == buckets.size() ? "+" : std::format("-{}", (i + 1) * 4), buckets[i]);
    }
    utils::info("GN03 frames: spread {}", spread);
    utils::info("GN03 frames: at the end the arena held {} vertices, {} of them holes, and drew {}; {} chunks "
                "waited for room ({} rejections)",
                final_used, final_holes, final_drawn, final_postponed, rejections);
    if (live_rows != 0) {
      utils::info("GN03 frames: {:.1f} of {:.1f} chunks were inside the view frustum on average ({:.0f}% of the "
                  "window drawn)",
                  double(visible_rows) / double(frames), double(live_rows) / double(frames),
                  100.0 * double(visible_rows) / double(live_rows));
    }
  }
};

// ЦЕНА ПАССОВ НА УСТРОЙСТВЕ. Процессорные фазы отвечают на «сколько стоит собрать кадр», но не на
// «сколько стоит его нарисовать», а у этой площадки второе — отдельный вопрос: арена рисуется ОДНИМ
// вызовом на [0, high_water), то есть вместе с дырками выгруженных чанков, и во что обходятся сами
// дырки, догадкой не установить.
struct gpu_timings {
  struct pass {
    std::string name;
    double total = 0.0;
    double worst = 0.0;
  };
  std::vector<pass> passes;
  double frame_total = 0.0;
  double frame_worst = 0.0;
  size_t samples = 0;

  void add(const std::span<const painter::gpu_pass_timing> measured, const double frame_milliseconds) {
    if (passes.size() != measured.size()) {
      passes.assign(measured.size(), pass{});
      for (size_t i = 0; i < measured.size(); ++i) {
        passes[i].name = measured[i].name;
      }
    }
    for (size_t i = 0; i < measured.size(); ++i) {
      passes[i].total += measured[i].milliseconds;
      passes[i].worst = std::max(passes[i].worst, measured[i].milliseconds);
    }
    frame_total += frame_milliseconds;
    frame_worst = std::max(frame_worst, frame_milliseconds);
    ++samples;
  }

  void report() const {
    if (samples == 0) {
      utils::info("GN03 GPU timings: no samples collected");
      return;
    }
    const double count = double(samples);
    for (const auto& measured : passes) {
      utils::info("GN03 GPU pass {:>14}: {:.3f} ms average, {:.2f} ms worst", measured.name,
                  measured.total / count, measured.worst);
    }
    utils::info("GN03 GPU whole frame: {:.3f} ms average, {:.2f} ms worst over {} frames", frame_total / count,
                frame_worst, samples);
  }
};

// ВИДЕН ЛИ ЧАНК. Куб чанка проверяется по восьми углам в КЛИПОВЫХ координатах: если все восемь
// оказались за одной и той же плоскостью, куб целиком за ней, и рисовать его незачем. Проверка
// консервативна в правильную сторону — она может оставить невидимый чанк, но не может убрать
// видимый, а «убрала видимый» выглядело бы точно как дырка в мире.
//
// Проекция здесь обратная и бесконечная, поэтому дальней плоскости нет вовсе: далёкий чанк прячет
// туман, а не отсечение. Ближняя выражается через `w`: за камерой у него меняется знак.
bool chunk_is_visible(const glm::mat4& view_projection, const glm::vec3& low, const float span,
                      const float near_plane) {
  uint32_t outside_left = 0, outside_right = 0, outside_bottom = 0, outside_top = 0, outside_near = 0;
  for (uint32_t corner = 0; corner < 8; ++corner) {
    const glm::vec3 point(low.x + ((corner & 1u) != 0 ? span : 0.0f), low.y + ((corner & 2u) != 0 ? span : 0.0f),
                          low.z + ((corner & 4u) != 0 ? span : 0.0f));
    const glm::vec4 clip = view_projection * glm::vec4(point, 1.0f);
    outside_left += clip.x < -clip.w ? 1u : 0u;
    outside_right += clip.x > clip.w ? 1u : 0u;
    outside_bottom += clip.y < -clip.w ? 1u : 0u;
    outside_top += clip.y > clip.w ? 1u : 0u;
    outside_near += clip.w < near_plane ? 1u : 0u;
  }
  return outside_left != 8 && outside_right != 8 && outside_bottom != 8 && outside_top != 8 && outside_near != 8;
}

// Часы фазы. Отдельный тип, потому что фаз девять, и написать `steady_clock::now()` восемнадцать раз
// означало бы однажды забыть одну.
class phase_clock {
public:
  phase_clock(frame_profile& profile, const frame_phase phase) :
    profile_(profile), phase_(phase), start_(std::chrono::steady_clock::now()) {}
  ~phase_clock() {
    profile_.add(phase_, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start_).count());
  }

private:
  frame_profile& profile_;
  frame_phase phase_;
  std::chrono::steady_clock::time_point start_;
};

void error_callback(const int error, const char* message) noexcept {
  utils::warn("GN03 input error {}: {}", error, message);
}

void key_callback(GLFWwindow* window, const int key, const int scancode, const int action, const int) noexcept {
  input::events::update_key(scancode, action);
  if (key == escape_key && action == 1) {
    input::set_should_close(window, true);
  }
}

void scene_key_callback(GLFWwindow*, int, const int scancode, const int action, int) noexcept {
  input::events::update_key(scancode, action);
}

void scene_mouse_callback(GLFWwindow*, const int button, const int action, int) noexcept {
  input::events::update_mouse_button(button, action);
}

void framebuffer_callback(GLFWwindow*, const int width, const int height) noexcept {
  pending_width = width > 0 ? uint32_t(width) : 0u;
  pending_height = height > 0 ? uint32_t(height) : 0u;
  resize_pending = pending_width != 0 && pending_height != 0;
}

void bind_key(const std::string_view event, const std::string_view canonical) {
  const auto [key, scancode] = input::key_from_canonical(canonical);
  if (key < 0 || scancode < 0) {
    utils::error{}("GN03 could not resolve input key '{}'", canonical);
  }
  input::events::set_key(event, scancode, key);
}

std::vector<const char*> instance_extensions(const bool validation) {
  uint32_t count = 0;
  const char** required = input::get_required_instance_extensions(&count);
  std::vector<const char*> extensions(required, required + count);
  if (validation) {
    extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
  }
  return extensions;
}

// Блок камеры. Раскладка ОДНА на все шейдеры и лежит одним файлом (shaders/camera_block.glsl):
// std140 читается по смещениям, поэтому пропуск поля в одной копии не даёт ни ошибки, ни
// предупреждения — все следующие поля просто читаются с чужого места.
struct alignas(16) camera_block {
  glm::mat4 view_projection;
  glm::mat4 inverse_view_projection;
  glm::vec4 camera_position;
  glm::vec4 sun_direction;
  glm::vec4 sky_colour;
  // Размер чанка в метрах, дальность видимости, режим представления, сила сетки чанков.
  glm::vec4 params;
  glm::vec4 viewport_near;
  // Атмосфера: [0] — цвет воды и признак подводного режима, [1] — начало и конец полной
  // плотности тумана, дальность и сила фонаря, [2] — рассеянный свет и мутность воды.
  glm::vec4 atmosphere[3];
};
static_assert(sizeof(camera_block) == 256);

void write_buffer(painter::graphics_base& base, const std::string_view name, const void* data, const size_t bytes) {
  const uint32_t slot = base.find_resource(name);
  if (slot == painter::invalid_resource_slot) {
    utils::error{}("GN03 buffer '{}' is absent", name);
  }
  const auto frame = base.get_current_buffer_resource_frame(slot);
  if (frame.mapped == nullptr || bytes > frame.sub.size) {
    utils::error{}("GN03 cannot write '{}': capacity {}, requested {}", name, frame.sub.size, bytes);
  }
  if (bytes != 0) {
    std::memcpy(static_cast<uint8_t*>(frame.mapped) + frame.sub.offset, data, bytes);
  }
}

void write_overlay(painter::graphics_base& base, const playground::visage_overlay& overlay, const bool visible) {
  write_buffer(base, "ui_vertices", overlay.vertices().data(), overlay.vertices().size());
  write_buffer(base, "ui_indices", overlay.indices().data(), overlay.indices().size());
  const auto commands = overlay.commands();
  const uint32_t slot = base.find_resource("ui_commands");
  const auto frame = base.get_current_buffer_resource_frame(slot);
  const uint32_t count = visible ? uint32_t(commands.size()) : 0u;
  auto* destination = static_cast<uint8_t*>(frame.mapped) + frame.sub.offset;
  std::memcpy(destination, &count, sizeof(count));
  if (count != 0) {
    std::memcpy(destination + sizeof(count), commands.data(), commands.size_bytes());
  }
}

void bind_texture_descriptor(painter::graphics_base& base, const painter::assets_base& assets) {
  const uint32_t slot = base.find_descriptor("ui_textures");
  if (slot == painter::invalid_resource_slot) {
    utils::error{}("GN03 descriptor 'ui_textures' is absent");
  }
  auto& descriptor = base.descriptors[slot];
  const vk::ImageView fallback(assets.default_texture_view());
  std::vector<vk::DescriptorImageInfo> images(descriptor.texture_count);
  for (uint32_t i = 0; i < descriptor.texture_count; ++i) {
    vk::ImageView view;
    if (i < assets.texture_slots.size()) {
      view = assets.texture_slots[i].view;
    }
    images[i] = vk::DescriptorImageInfo(vk::Sampler{}, view ? view : fallback,
                                        vk::ImageLayout::eShaderReadOnlyOptimal);
  }
  std::vector<vk::WriteDescriptorSet> writes;
  for (const auto raw_set : descriptor.sets) {
    if (raw_set == VK_NULL_HANDLE) {
      continue;
    }
    vk::WriteDescriptorSet write;
    write.dstSet = raw_set;
    write.dstBinding = uint32_t(descriptor.layout.size());
    write.descriptorCount = descriptor.texture_count;
    write.descriptorType = vk::DescriptorType::eSampledImage;
    write.pImageInfo = images.data();
    writes.push_back(write);
  }
  vk::Device(base.device).updateDescriptorSets(writes, nullptr);
}

void dump_scene(painter::graphics_base& base, const std::string& path) {
  const uint32_t slot = base.find_resource("scene_color");
  const auto frame = base.get_current_image_resource_frame(slot);
  const auto [width, height] = base.swapchain_extent();
  const size_t bytes = size_t(width) * height * sizeof(uint16_t) * 4;

  vma::Allocator allocator(base.allocator);
  vk::BufferCreateInfo buffer_info{};
  buffer_info.usage = vk::BufferUsageFlagBits::eTransferDst;
  buffer_info.size = bytes;
  vma::AllocationCreateInfo allocation_info{};
  allocation_info.usage = vma::MemoryUsage::eGpuToCpu;
  allocation_info.flags = vma::AllocationCreateFlagBits::eMapped;
  auto [allocation, staging] = allocator.createBuffer(buffer_info, allocation_info);

  vk::Device device(base.device);
  vk::CommandBufferAllocateInfo command_info{};
  command_info.commandPool = base.command_pool;
  command_info.level = vk::CommandBufferLevel::ePrimary;
  command_info.commandBufferCount = 1;
  const auto buffers = device.allocateCommandBuffers(command_info);
  vk::CommandBuffer task(buffers[0]);
  task.begin(vk::CommandBufferBeginInfo(vk::CommandBufferUsageFlagBits::eOneTimeSubmit));
  vk::BufferImageCopy region{};
  region.imageSubresource.aspectMask = vk::ImageAspectFlagBits::eColor;
  region.imageSubresource.layerCount = 1;
  region.imageSubresource.baseArrayLayer = frame.sub.base_array_layer;
  region.imageExtent = vk::Extent3D{width, height, 1};
  task.copyImageToBuffer(frame.handle, vk::ImageLayout::eTransferSrcOptimal, staging, region);
  task.end();

  const vk::Fence fence = device.createFence({});
  vk::SubmitInfo submit{};
  submit.commandBufferCount = 1;
  submit.pCommandBuffers = &task;
  {
    const auto lock = base.graphics.lock();
    if (vk::Queue(base.graphics.handle()).submit(1, &submit, fence) != vk::Result::eSuccess) {
      utils::error{}("GN03 could not submit the frame dump");
    }
  }
  if (device.waitForFences(fence, true, size_t(1000) * 1000 * 1000) != vk::Result::eSuccess) {
    utils::error{}("GN03 frame dump timed out");
  }

  const auto info = allocator.getAllocationInfo(allocation);
  const auto* halfs = static_cast<const uint16_t*>(info.pMappedData);
  std::string ppm = "P6\n" + std::to_string(width) + " " + std::to_string(height) + "\n255\n";
  ppm.reserve(ppm.size() + size_t(width) * height * 3);
  for (size_t i = 0; i < size_t(width) * height; ++i) {
    for (uint32_t channel = 0; channel < 3; ++channel) {
      const float value = glm::detail::toFloat32(glm::detail::hdata(halfs[i * 4 + channel]));
      ppm.push_back(char(uint8_t(std::clamp(value, 0.0f, 1.0f) * 255.0f + 0.5f)));
    }
  }
  if (!file_io::write(std::span<const char>(ppm.data(), ppm.size()), path, file_io::type::binary)) {
    utils::error{}("GN03 could not write the dump '{}'", path);
  }
  device.destroy(fence);
  device.free(base.command_pool, buffers);
  allocator.destroyBuffer(staging, allocation);
}

} // namespace

int run_viewer(const viewer_options& options, const factory_builder& builder) {
  pending_width = options.width;
  pending_height = options.height;

  const double chunk_span = double(options.chunk_cells) * options.cell_size;

  input::init input_runtime(&error_callback);
  input::events::init();
  painter::load_dispatcher1();

  vk::ApplicationInfo app_info{};
  app_info.pApplicationName = options.overlay_title.c_str();
  app_info.applicationVersion = VK_MAKE_VERSION(0, 1, 0);
  app_info.pEngineName = "devils_engine";
  app_info.engineVersion = VK_MAKE_VERSION(0, 1, 0);
  app_info.apiVersion = VK_API_VERSION_1_0;

  const auto extensions = instance_extensions(options.validation);
  vk::InstanceCreateInfo instance_info{};
  instance_info.pApplicationInfo = &app_info;
  instance_info.enabledExtensionCount = uint32_t(extensions.size());
  instance_info.ppEnabledExtensionNames = extensions.data();
  if (options.validation) {
    if (!painter::check_validation_layer_support(painter::default_validation_layers)) {
      utils::error{}("GN03 requested validation, but the layers are unavailable");
    }
    instance_info.enabledLayerCount = uint32_t(painter::default_validation_layers.size());
    instance_info.ppEnabledLayerNames = painter::default_validation_layers.data();
  }

  const VkInstance instance = vk::createInstance(instance_info);
  painter::load_dispatcher2(instance);
  const VkDebugUtilsMessengerEXT messenger =
    options.validation ? painter::create_debug_messenger(instance) : VK_NULL_HANDLE;
  GLFWwindow* window = input::create_window(options.width, options.height, options.window_title.c_str());
  VkSurfaceKHR surface_handle = VK_NULL_HANDLE;
  if (input::create_window_surface(instance, window, nullptr, &surface_handle) != uint32_t(vk::Result::eSuccess)) {
    utils::error{}("GN03 could not create the window surface");
  }

  painter::system_info system(instance);
  system.check_devices_surface_capability(surface_handle);
  const auto physical = system.choose_physical_device();
  const auto queue_plan = painter::make_device_queue_plan(physical);
  painter::device_maker device_maker(instance);
  device_maker.beginDevice(physical.handle);
  for (uint32_t i = 0; i < queue_plan.request_count; ++i) {
    device_maker.createQueue(queue_plan.requests[i].family, queue_plan.requests[i].count);
  }
  device_maker.features(vk::PhysicalDevice(physical.handle).getFeatures());
  device_maker.setExtensions(painter::default_device_extensions);
  const VkDevice device = device_maker.create({}, "gn03.device");
  painter::load_dispatcher3(device);
  const auto queues = painter::device_queues::get(device, queue_plan);

  int exit_code = 0;
  {
    auto modules = options.scene ? options.scene->modules : std::vector<std::filesystem::path>{};
    modules.emplace_back(PLAYGROUND_CHUNK_VIEWER_RESOURCE_ROOT);
    modules.emplace_back(PLAYGROUND_COMMON_RESOURCE_ROOT);
    playground::render_resources resources{std::span<const std::filesystem::path>(modules)};
    painter::graphics_base base(instance, device, physical.handle, painter::presentation_engine_type::main);
    base.create_allocator();
    base.create_command_pool(queues.graphics);
    base.create_descriptor_pool();

    const std::string cache_path = utils::cache_folder() + "gn03_streaming_volume.pipeline_cache";
    base.get_or_create_pipeline_cache(cache_path);
    const std::string graph_name = options.scene ? options.scene->graph : "gn03_volume";
    base.set_startup_graph(graph_name);
    auto render_config = resources.prepare(base);
    if (base.commit_parsed_resources(render_config) != 0) {
      utils::error{}("GN03 could not commit render graph '{}'", graph_name);
    }
    if (options.uncapped || options.async_present) {
      base.set_present_mode(painter::physical_device_present_mode::values::mailbox,
                            painter::physical_device_present_mode::values::immediate);
    }
    base.set_surface(surface_handle, options.width, options.height);
    base.resize_viewport(options.width, options.height);
    base.populate_constant_default_values();
    const uint32_t graph = base.find_render_graph(graph_name);
    if (graph == painter::invalid_resource_slot) {
      utils::error{}("GN03 render graph '{}' was not found", graph_name);
    }
    base.change_render_graph(graph);

    // Снимок кадра шагом графа: граф обязан объявлять пасс съёма, иначе ключ не выполним. Цель сцены
    // scene_color — HDR, поэтому источник копии — её 8-битный блит capture_color, как в PHY03.
    painter::frame_readback capture;
    if (!options.screenshot.empty() && !capture.bind(base, {.source = "capture_color"})) {
      utils::error{}("GN03 viewer: render graph '{}' declares no frame capture pass (counter frame_capture, "
                     "source capture_color, readback buffer frame_readback), so --screenshot '{}' cannot be taken",
                     graph_name, options.screenshot);
    }
    bool capture_requested = false;
    bool captured = false;

    painter::assets_base assets(device, physical.handle);
    assets.create_fence();
    assets.create_allocator(instance);
    assets.create_command_buffer(queues.transfer, queues.graphics);
    assets.set_graphics_base(&base);
    assets.create_default_texture();

    playground::visage_overlay overlay(
      resources, assets, "ui/lab_overlay",
      playground::overlay_description{
        options.overlay_title, options.overlay_summary, options.overlay_controls});
    bind_texture_descriptor(base, assets);
    const auto scene_upload = options.scene && options.scene->setup
      ? options.scene->setup(resources, base, assets) : viewer_scene::frame_upload{};

    // Арена не может быть больше объявленного буфера. Объявление живёт в конфиге графа, потому что
    // это цена по видеопамяти, и генератор с площадкой здесь одинаковы: свою стоимость надо назвать
    // до запуска, а не выяснять на середине полёта.
    const uint32_t arena_slot = base.find_resource("surface_vertices");
    if (arena_slot == painter::invalid_resource_slot) {
      utils::error{}("GN03 buffer 'surface_vertices' is absent");
    }
    const auto arena_frame = base.get_current_buffer_resource_frame(arena_slot);
    const size_t declared_vertices = arena_frame.sub.size / sizeof(gpu_vertex);
    size_t arena_vertices = options.arena_vertices;
    if (arena_vertices > declared_vertices) {
      utils::warn("GN03: arena asked for {} vertices, but the render config declares room for {} — using the "
                  "declared number",
                  arena_vertices, declared_vertices);
      arena_vertices = declared_vertices;
    }

    // Отрезок, возвращённый ареной, ждёт столько кадров, сколько их бывает в полёте: устройство
    // читает арену, и кадры, уже отданные ему, ссылаются на прежние вершины.
    vertex_arena arena(arena_vertices, 768, base.frames_in_flight() + 1, options.scrub_budget);

    // ТАБЛИЦА СМЕЩЕНИЙ ЧАНКОВ — то, что делает «всё относительно камеры» дешёвым. Вершина знает
    // только свои координаты внутри чанка и номер слота; куда этот чанк попадает относительно чанка
    // камеры, говорит эта таблица, и она пишется целиком каждый кадр — по одному вектору на чанк, а
    // не на вершину. Поэтому уход камеры из чанка стоит килобайты записи вместо десятков мегабайт.
    const uint32_t offsets_slot = base.find_resource("chunk_offsets");
    if (offsets_slot == painter::invalid_resource_slot) {
      utils::error{}("GN03 buffer 'chunk_offsets' is absent");
    }
    const size_t declared_slots = base.get_current_buffer_resource_frame(offsets_slot).sub.size / sizeof(glm::vec4);
    if (declared_slots < max_chunk_slots) {
      utils::error{}("GN03: the render config declares room for {} chunk offsets, but the arena hands out {} "
                     "slots — the two numbers must agree",
                     declared_slots, max_chunk_slots);
    }
    std::vector<glm::vec4> chunk_offsets(max_chunk_slots, glm::vec4(0.0f));

    // СУЩНОСТИ ЖИВУТ С ЧАНКОМ, поэтому и хранятся по его ключу: выгрузка чанка — это и их выгрузка.
    // Второй арены им не нужно, и это не экономия, а разница масштаба: вершин миллионы, сущностей
    // десяток на чанк, поэтому дешевле каждый кадр привести их к системе чанка камеры на процессоре,
    // чем заводить им слоты, таблицу смещений и отложенное освобождение.
    std::unordered_map<originator::chunk_key, std::vector<chunk_prop>, chunk_key_hash> chunk_props;
    const uint32_t props_slot = base.find_resource("prop_instances");
    if (props_slot == painter::invalid_resource_slot) {
      utils::error{}("GN03 buffer 'prop_instances' is absent");
    }
    const size_t prop_instance_limit =
      base.get_current_buffer_resource_frame(props_slot).sub.size / sizeof(gpu_prop);
    std::vector<gpu_prop> prop_instances;
    prop_instances.reserve(prop_instance_limit);

    // ОТЛАДОЧНЫЕ ЛИНИИ хоста. Список приходит в мировых метрах из фонового потока и меняется, только
    // когда камера ушла далеко; к чанку камеры он приводится каждый кадр, как сущности.
    const uint32_t lines_slot = base.find_resource("line_vertices");
    if (lines_slot == painter::invalid_resource_slot) {
      utils::error{}("GN03 buffer 'line_vertices' is absent");
    }
    const size_t line_vertex_limit =
      base.get_current_buffer_resource_frame(lines_slot).sub.size / sizeof(glm::vec4);
    std::vector<glm::vec4> line_vertices;
    line_vertices.reserve(line_vertex_limit);
    std::vector<debug_line> world_lines;
    // Запрос линий — фоновая задача рабочих потоков стримера; результат забирается из этого ящика. Ящик
    // новый у каждого стримера: задача, отброшенная вместе со старым стримером, не держит запрос вечно.
    struct line_mailbox {
      std::mutex lock;
      bool busy = false, ready = false;
      std::vector<debug_line> lines;
    };
    auto line_box = std::make_shared<line_mailbox>();
    glm::dvec3 line_anchor{};
    uint64_t line_seed = 0;
    bool line_requested = false;
    uint32_t lines_mode = options.lines ? std::min<uint32_t>(options.lines_mode, 2u) : 0u;
    size_t dropped_props = 0;

    if (options.memory == nullptr) {
      utils::error{}("GN03 viewer needs the world memory: a world without one is a different contract");
    }
    auto& memory = *options.memory;
    std::vector<world_memory::joined_prop> visible;
    // Ближайшая веха и её имя: взаимодействие всегда с одной, и она же подписана в оверлее, иначе
    // «нажал и ничего не произошло» не отличить от «нажал не на то».
    prop_id nearest_id{};
    bool nearest_found = false;
    float nearest_distance = 0.0f;
    bool nearest_marked = false;

    std::vector<tunable_value> tunables = options.tunables;
    uint64_t seed = options.seed;
    const auto overrides_of = [&tunables]() {
      std::vector<std::pair<std::string, double>> result;
      result.reserve(tunables.size());
      for (const auto& tunable : tunables) {
        result.emplace_back(tunable.range.name, tunable.value);
      }
      return result;
    };

    auto window_state = options.window;
    auto streamer = std::make_unique<chunk_streamer>(builder(overrides_of(), seed), options.workers, options.prefetch);

    input::events::clear_bindings();
    bind_key("camera_forward", "key_w");
    bind_key("camera_back", "key_s");
    bind_key("camera_left", "key_a");
    bind_key("camera_right", "key_d");
    bind_key("camera_down", "key_q");
    bind_key("camera_up", "key_e");
    bind_key("camera_fast", "left_shift");
    bind_key("mode_next", "key_m");
    bind_key("toggle_grid", "key_g");
    bind_key("toggle_overlay", "key_u");
    bind_key("setting_next", "tab");
    bind_key("setting_decrease", "minus");
    bind_key("setting_increase", "equal");
    bind_key("apply", "enter");
    bind_key("new_seed", "key_n");
    // ВЗАИМОДЕЙСТВИЕ, ради которого память и заводится: забрать веху и переключить пометку. Обе
    // операции меняют не мир, а ОТЛИЧИЕ мира от выводимого.
    bind_key("collect", "key_f");
    bind_key("mark", "key_r");
    bind_key("lines_mode", "key_l");
    escape_key = input::glfw_key_from_canonical("escape");
    if (options.scene && options.scene->bind_input) {
      options.scene->bind_input();
      input::set_window_callback(window, &scene_key_callback);
      input::set_window_callback(window, &scene_mouse_callback);
    } else {
      input::set_window_callback(window, &key_callback);
    }
    input::set_framebuffer_size_callback(window, &framebuffer_callback);
    input::set_cursor_input_mode(window, DEVILS_ENGINE_INPUT_CURSOR_DISABLED);
    input::set_raw_mouse_motion(window);

    playground::free_camera camera;
    // КАМЕРА ХРАНИТ ПОЗИЦИЮ ВНУТРИ СВОЕГО ЧАНКА, а не в мире: мировое место — это целый ключ чанка
    // плюс это смещение. Поэтому у полёта нет предела точности: сколько бы наблюдатель ни улетел,
    // числа кадра остаются в пределах одного чанка, а ключ растёт целыми.
    //
    // Начинает камера НАД поверхностью и смотрит вниз-вдоль. Первая попытка ставила её на высоту
    // трёх четвертей чанка, и это оказалось ВНУТРИ горы: рельеф доходит до 1.35 амплитуды, то есть
    // до тридцати с лишним метров, и первый кадр выходил чёрным — понять, генерируется ли мир,
    // было нельзя. Два чанка вверх выше любой вершины при настройках по умолчанию.
    // НАКОПИТЕЛЬ ПОЗИЦИИ — В DOUBLE, и это отдельная болезнь от плавающего начала координат.
    // Плавающее начало лечит РАЗРЕШЕНИЕ (числа остаются малыми), но не НАКОПЛЕНИЕ: сложение во float
    // округляется на каждом кадре, и миллион кадров дал 0.36 метра сноса — за пару игровых сессий
    // видимую величину. Ширина накопителя это и убирает: в double остаётся 10^-9 метра.
    //
    // Камере при этом отдаётся float ОДНИМ преобразованием на кадр — ей нужна матрица вида, а не
    // накопление, и величина там мала, поэтому преобразование точно.
    local_frame observer;
    observer.key = options.start;
    observer.position = options.start_offset_valid ? options.start_offset
                                                   : glm::dvec3(chunk_span * 0.5, 0.0, chunk_span * 0.5);
    camera.position = glm::vec3(observer.position);
    camera.pitch = options.start_offset_valid ? options.start_pitch : -0.45f;
    if (options.start_offset_valid) {
      camera.yaw = options.start_yaw;
    }
    camera.move_speed = options.move_speed > 0 ? float(options.move_speed) : float(chunk_span) * 0.6f;
    camera.fast_multiplier = 5.0f;

    auto [mouse_x, mouse_y] = input::cursor_pos(window);
    auto previous_time = std::chrono::steady_clock::now();
    const auto start_time = previous_time;
    playground::frame_pacer pacer(options.uncapped ? 0u : 60u);

    painter::graphics_ctx context;
    context.base = &base;
    context.assets = &assets;
    painter::gpu_timestamp_profiler gpu_profiler(base);
    gpu_timings gpu;
    context.set_gpu_profiler(&gpu_profiler);
    if (!gpu_profiler.available()) {
      utils::warn("GN03: GPU timestamps are unavailable on this device; the cost of drawing the arena stays "
                  "unmeasured");
    }

    static constexpr std::array<const char*, 4> mode_names{{"shaded", "normals", "slope", "biome"}};
    size_t mode = std::min(options.mode, mode_names.size() - 1);
    bool grid_visible = options.grid;
    bool overlay_visible = options.initial_overlay;
    size_t setting = 0;
    bool settings_dirty = false;
    size_t rejected_chunks = 0;
    // Посчитанная геометрия, для которой пока нет места в арене.
    std::vector<chunk_mesh> postponed;
    uint32_t drawn_frames = 0;

    std::array<bool, 12> latches{};
    const auto pressed_once = [&](const std::string_view event, const size_t slot) {
      if (slot >= latches.size()) {
        utils::error{}("GN03 viewer: key latch {} for '{}' is outside the {} declared latches", slot, event,
                       latches.size());
      }
      const bool down = input::events::is_pressed(event);
      const bool fired = down && !latches[slot];
      latches[slot] = down;
      return fired;
    };

    window_state.centre = observer.key;
    streamer->set_window(window_state);
    glm::dvec3 heading{0.0};

    frame_profile profile;
    const auto loading_began = std::chrono::steady_clock::now();
    auto flight_began = loading_began;
    bool flight_started = !(options.realtime_flight && options.flight_speed > 0.0);
    const auto initial_window = window_state;
    double flight_distance = 0.0, near_ready_seconds = -1.0;
    size_t ready_flight_frames = 0, holed_flight_frames = 0;
    size_t active_over_budget = 0;
    double active_frame_ms = 0.0, active_worst_ms = 0.0;
    std::vector<double> active_frame_samples;
    std::string title_suffix;

    while (!input::should_close(window)) {
      const auto frame_start = std::chrono::steady_clock::now();
      input::poll_events();
      const auto now = std::chrono::steady_clock::now();
      const float measured = std::clamp(std::chrono::duration<float>(now - previous_time).count(), 0.0f, 0.1f);
      // Пока ждём снимок, мир и камера стоят: в файл попадает ровно кадр после --frames.
      const float dt = capture_requested ? 0.0f : options.fixed_step ? 1.0f / 60.0f : measured;
      previous_time = now;
      input::events::update(size_t(dt * 1.0e6f));

      if (resize_pending) {
        vk::Device(device).waitIdle();
        base.resize_viewport(pending_width, pending_height);
        resize_pending = false;
      }

      const auto [next_mouse_x, next_mouse_y] = input::cursor_pos(window);
      playground::camera_motion motion;
      motion.forward =
        float(input::events::is_pressed("camera_forward")) - float(input::events::is_pressed("camera_back"));
      motion.right =
        float(input::events::is_pressed("camera_right")) - float(input::events::is_pressed("camera_left"));
      motion.up = float(input::events::is_pressed("camera_up")) - float(input::events::is_pressed("camera_down"));
      motion.fast = input::events::is_pressed("camera_fast");
      motion.look_delta = {float(next_mouse_x - mouse_x), float(next_mouse_y - mouse_y)};
      mouse_x = next_mouse_x;
      mouse_y = next_mouse_y;
      controlled_view controlled;
      const float aspect = float(std::max(pending_width, 1u)) / float(std::max(pending_height, 1u));
      if (options.control) {
        controlled = options.control(motion, dt, aspect);
        if (controlled.close) break;
        if (controlled.title_suffix != title_suffix) {
          title_suffix = controlled.title_suffix;
          const auto title = title_suffix.empty() ? options.window_title
            : std::format("{} | {}", options.window_title, title_suffix);
          input::set_window_title(window, title);
        }
        observer = controlled.eye;
        camera.yaw = controlled.yaw;
        camera.pitch = controlled.pitch;
      } else {
        // ПОЛЁТ ПО ЗАПИСИ. Заменяет ввод целиком, а не добавляется к нему: замер обязан быть
        // повторяемым, а полёт, наигранный руками, каждый раз идёт другой дорогой — сравнивать два
        // таких прогона нельзя.
        if (options.flight_speed > 0.0) {
          motion = playground::camera_motion{};
          motion.forward = flight_started ? 1.0f : 0.0f;
          camera.pitch = 0.0f;
          camera.yaw = 0.35f;
          if (options.flight_turn_seconds > 0 && flight_started) {
            const double elapsed = std::chrono::duration<double>(now - flight_began).count();
            camera.yaw += float(std::floor(elapsed / options.flight_turn_seconds)) * 1.57079632679f;
          }
          camera.move_speed = float(options.flight_speed);
        }
        // Взгляд применяется камерой, а движение НАКАПЛИВАЕТСЯ ЗДЕСЬ, в double. Порядок тот же, что у
        // `update`: сначала взгляд, потом смещение по новому направлению.
        camera.look(motion);
        // ШАГ ПОЛЁТА ОГРАНИЧЕН СВЕРХУ, и это условие сравнимости замеров. Чистые часы делают прогоны
        // несравнимыми в одну сторону (быстрый прогон за те же 2500 кадров пролетает меньше мира, то
        // есть выбрасывает меньше чанков), а чистые кадры — в другую (кадр дешевле, значит мир едет
        // быстрее реального времени, и генератор перестаёт успевать вовсе). Ограничение сверху при
        // темпе в шестьдесят кадров даёт и одну дорогу, и одну скорость относительно генератора.
        const float step_dt = options.flight_speed > 0.0 && !options.realtime_flight ? std::min(dt, 1.0f / 60.0f) : dt;
        glm::dvec3 moved = glm::dvec3(camera.displacement(motion, step_dt));
        if (glm::length(moved) > 0.0) heading = glm::normalize(moved);
        if (options.guard_radius >= 0 && glm::length(moved) > 0.0) {
          const glm::dvec3 next = observer.position + moved;
          const originator::chunk_key target{observer.key.x + int64_t(std::floor(next.x / chunk_span)),
                                             observer.key.y + int64_t(std::floor(next.y / chunk_span)),
                                             observer.key.z + int64_t(std::floor(next.z / chunk_span))};
          if (!(target == observer.key)) {
            bool ready = true;
            const int64_t r = options.guard_radius;
            for (int64_t z = -r; z <= r && ready; ++z)
              for (int64_t y = -r; y <= r && ready; ++y)
                for (int64_t x = -r; x <= r && ready; ++x) {
                  ready = streamer->present({target.x + x, target.y + y, target.z + z});
                }
            if (!ready) {
              moved = glm::dvec3(0.0);
              ++profile.held_frames;
            }
          }
        }
        observer.position += moved;
        if (options.realtime_flight) flight_distance += glm::length(moved);

        // ВЫХОД ИЗ ЧАНКА: ключ меняется, а позиция заворачивается внутрь. Это и есть весь механизм
        // плавающего начала координат — ни арену, ни таблицу пересчитывать не нужно, потому что
        // таблица и так пишется каждый кадр, а вершины лежат в координатах своих чанков.
        rebase(observer, chunk_span);
      }
      camera.position = glm::vec3(observer.position);

      if (pressed_once("mode_next", 0)) {
        mode = (mode + 1) % mode_names.size();
      }
      if (options.lines && pressed_once("lines_mode", 10)) {
        lines_mode = (lines_mode + 1) % 3;
      }
      if (pressed_once("toggle_grid", 1)) {
        grid_visible = !grid_visible;
      }
      if (pressed_once("toggle_overlay", 2)) {
        overlay_visible = !overlay_visible;
      }
      if (!tunables.empty()) {
        if (pressed_once("setting_next", 3)) {
          setting = (setting + 1) % tunables.size();
        }
        auto& current = tunables[setting];
        if (pressed_once("setting_decrease", 4)) {
          const double moved = current.range.advance(current.value, -1);
          settings_dirty = settings_dirty || moved != current.value;
          current.value = moved;
        }
        if (pressed_once("setting_increase", 5)) {
          const double moved = current.range.advance(current.value, 1);
          settings_dirty = settings_dirty || moved != current.value;
          current.value = moved;
        }
      }

      bool rebuild = false;
      if (!options.control && pressed_once("new_seed", 6)) {
        // Хеш, а не +1: соседние зёрна дают похожие первые решения, и «другой мир» получается
        // подозрительно знакомым.
        uint64_t next = seed + 0x9e3779b97f4a7c15ull;
        next = (next ^ (next >> 30)) * 0xbf58476d1ce4e5b9ull;
        next = (next ^ (next >> 27)) * 0x94d049bb133111ebull;
        seed = (next ^ (next >> 31)) & 0x7fffffffull;
        rebuild = true;
      }
      if (!options.control && pressed_once("apply", 7) && settings_dirty) {
        rebuild = true;
      }

      if (rebuild) {
        // Другие числа — другой мир, значит вся посчитанная геометрия устарела целиком. Стример
        // пересобирается вместе с пайплайнами рабочих потоков, арена очищается, и мир строится
        // заново от камеры: половина старого мира рядом с половиной нового — это не «быстрее», это
        // мир, которого нет.
        vk::Device(device).waitIdle();
        streamer.reset();
        line_box = std::make_shared<line_mailbox>();
        arena = vertex_arena(arena_vertices, 768, base.frames_in_flight() + 1, options.scrub_budget);
        chunk_props.clear();
        streamer = std::make_unique<chunk_streamer>(builder(overrides_of(), seed), options.workers, options.prefetch);
        window_state.centre = observer.key;
        streamer->set_window(window_state);
        settings_dirty = false;
        rejected_chunks = 0;
        postponed.clear();
      }

      // Окно чанков переставляется только при СМЕНЕ ключа: пересчёт списка на каждый кадр означал бы
      // сортировку сотен ключей ради того же самого набора. Обычно окно следует за камерой,
      // а внешний контроллер может выбрать центр независимо от неё.
      const auto stream_centre = options.control ? controlled.stream_centre : observer.key;
      if (!(stream_centre == window_state.centre)) {
        const phase_clock clock(profile, frame_phase::window);
        window_state.centre = stream_centre;
        streamer->set_window(window_state);
        ++profile.chunk_steps;
        if (options.prefetch_layers != 0 && glm::length(heading) > 0.0) {
          // Окно, сдвинутое вперёд по ходу на 1..N чанков, минус само окно; ближние сдвиги — срочнее.
          std::vector<originator::chunk_key> ahead;
          std::unordered_set<originator::chunk_key, chunk_key_hash> seen;
          for (uint32_t d = 1; d <= options.prefetch_layers; ++d) {
            const glm::dvec3 shift = heading * double(window_state.horizontal_radius + d);
            const originator::chunk_key moved_centre{window_state.centre.x + int64_t(std::lround(shift.x)),
                                                     window_state.centre.y + int64_t(std::lround(shift.y)),
                                                     window_state.centre.z + int64_t(std::lround(shift.z))};
            for (int64_t y = -window_state.vertical_radius; y <= window_state.vertical_radius; ++y)
              for (int64_t z = -window_state.horizontal_radius; z <= window_state.horizontal_radius; ++z)
                for (int64_t x = -window_state.horizontal_radius; x <= window_state.horizontal_radius; ++x) {
                  const originator::chunk_key k{moved_centre.x + x, moved_centre.y + y, moved_centre.z + z};
                  if (window_state.contains(k) || !seen.insert(k).second) continue;
                  ahead.push_back(k);
                }
          }
          streamer->set_prefetch(ahead);
        }
      }

      {
        const phase_clock clock(profile, frame_phase::evict);
        for (const auto& key : streamer->take_evicted()) {
          profile.zeroed_vertices += arena.remove(key);
          ++profile.evicted_chunks;
          chunk_props.erase(key);
        }
      }

      // ОТЛОЖЕННЫЕ ЧАНКИ ЖДУТ МЕСТА, А НЕ СЧИТАЮТСЯ ЗАНОВО. Первая версия возвращала не поместившийся
      // чанк в очередь стримера, и это оказалось молотилкой: место не появлялось, чанк считался
      // снова, и за две с половиной секунды рабочие потоки посчитали 717 чанков вместо 324 — то есть
      // грели машину вместо того, чтобы досчитать остальной мир. Геометрия уже посчитана, стоит она
      // мегабайты в оперативной памяти, и правильное решение — держать её и попробовать позже.
      const auto try_insert = [&](chunk_mesh& mesh) {
        if (arena.insert(mesh.key, mesh.vertices)) {
          ++profile.inserted_chunks;
          // Сущности принимаются вместе с геометрией и только вместе с ней: чанк, которого нет в
          // арене, не должен показывать свои вехи — иначе они висели бы над пустотой.
          if (!mesh.props.empty()) {
            chunk_props[mesh.key] = std::move(mesh.props);
          }
          return true;
        }
        if (rejected_chunks == 0) {
          utils::warn("GN03: the vertex arena is full ({} of {} vertices used) — the chunk at ({}, {}, {}) "
                      "waits for room; lower --radius or raise --arena",
                      arena.used(), arena.capacity(), mesh.key.x, mesh.key.y, mesh.key.z);
        }
        return false;
      };

      // Вставка мерится метками, а не областью видимости: она кончается посередине блока, потому что
      // дальше идёт проверка `can_draw`, которая может увести кадр совсем.
      const auto insert_start = std::chrono::steady_clock::now();

      // Сначала те, что уже ждут: иначе новый чанк занимал бы освободившееся место перед тем, кто
      // стоит в очереди дольше, и ждущий не попал бы в мир никогда.
      for (auto it = postponed.begin(); it != postponed.end();) {
        if (!window_state.contains(it->key)) {
          // Окно ушло: геометрия устарела, и держать её незачем. Стример при этом обязан узнать, что
          // чанка в мире нет, иначе он останется «присутствующим» без единого треугольника.
          streamer->forget(it->key);
          it = postponed.erase(it);
          continue;
        }
        if (!try_insert(*it)) {
          break;
        }
        it = postponed.erase(it);
      }

      // За кадр забирается ограниченное число чанков: копирование мегабайта в арену — это работа
      // кадра, и отдать ей весь кадр значило бы получить рывок ровно в тот момент, когда мир
      // появляется. Остальное подождёт следующего кадра, оно уже посчитано.
      constexpr size_t uploads_per_frame = 6;
      constexpr size_t postponed_limit = 96;
      chunk_mesh ready;
      for (size_t i = 0; i < uploads_per_frame && postponed.empty() && streamer->pop_ready(ready); ++i) {
        if (try_insert(ready)) {
          continue;
        }
        if (postponed.size() < postponed_limit) {
          postponed.push_back(std::move(ready));
        } else {
          // Список ждущих тоже стоит памяти. Дальше держать бессмысленно: столько чанков за раз в
          // арену не поместится ни при каком порядке, и это уже не задержка, а неверный размер арены.
          streamer->forget(ready.key);
        }
        ++rejected_chunks;
        break;
      }
      profile.add(frame_phase::insert,
                  std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - insert_start).count());

      if (!base.can_draw()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(8));
        continue;
      }

      capture.before_frame(base);
      base.prepare_frame();
      if (capture.busy()) {
        painter::captured_frame frame;
        const auto status = capture.collect(base, frame);
        if (status == painter::frame_readback::status::lost) {
          utils::error{}("GN03 viewer: screenshot '{}' was lost: the window was resized before the copy arrived",
                         options.screenshot);
        }
        if (status == painter::frame_readback::status::ready) {
          const auto saved =
            painter::write_image_file(options.screenshot, {frame.width, frame.height, frame.bgra, frame.pixels});
          if (!saved) utils::error{}("GN03 viewer: screenshot '{}': {}", options.screenshot, saved.error());
          utils::info("GN03 viewer: wrote {}x{} screenshot to '{}'", frame.width, frame.height, options.screenshot);
          captured = true;
        }
      }

      // Изменившиеся отрезки арены — и только они. Заливать всю арену каждый кадр значило бы везти
      // десятки мегабайт ради нескольких новых чанков.
      {
      const phase_clock upload_clock(profile, frame_phase::upload);
      const auto dirty = arena.take_dirty();
      if (!dirty.empty()) {
        const auto frame = base.get_current_buffer_resource_frame(arena_slot);
        if (frame.mapped == nullptr) {
          utils::error{}("GN03: the vertex arena is not host visible");
        }
        auto* destination = static_cast<uint8_t*>(frame.mapped) + frame.sub.offset;
        const auto mirror = arena.mirror();
        size_t moved = 0;
        for (const auto& region : dirty) {
          std::memcpy(destination + region.first * sizeof(gpu_vertex), mirror.data() + region.first,
                      region.count * sizeof(gpu_vertex));
          moved += region.count;
        }
        profile.uploaded_vertices += moved;
        profile.worst_upload_vertices = std::max(profile.worst_upload_vertices, moved);
      }
      }

      // Таблица смещений: по одной строке на чанк, лежащий в арене. Пишется целиком, потому что
      // после ухода камеры из чанка меняются ВСЕ строки сразу — и это дешевле любого учёта, кто
      // именно изменился: четыре тысячи векторов это 64 килобайта.
      // Матрица кадра считается ДО таблицы смещений, потому что таблица теперь отвечает и на вопрос
      // «виден ли чанк»: живая строка и видимая строка — одно и то же поле.
      const float near_plane = options.near_plane;
      const auto view = camera.view();
      const auto projection = playground::infinite_reverse_z_projection(glm::radians(70.0f), aspect, near_plane);
      const auto view_projection = projection * view;

      {
        const phase_clock clock(profile, frame_phase::offsets);
        // ТАБЛИЦА ПИШЕТСЯ ЦЕЛИКОМ И НАЧИНАЕТСЯ С НУЛЕЙ, и это не расточительство, а механизм: ноль в
        // `w` означает «этой строки нет», и шейдер схлопывает её вершины в точку. Отсюда выгрузка
        // чанка стоит НОЛЬ байтов арены — раньше она обнуляла его отрезок, то есть 384 килобайта на
        // чанк при сорока пяти чанках за шаг окна.
        std::fill(chunk_offsets.begin(), chunk_offsets.end(), glm::vec4(0.0f));
        for (const auto& live : arena.live()) {
          if (live.slot >= chunk_offsets.size()) {
            continue;
          }
          const auto offset = chunk_offset(live.key, observer.key, chunk_span);
          ++profile.live_rows;
          // ЧАНК, КОТОРОГО НЕ ВИДНО, ГАСИТСЯ ТОЙ ЖЕ СТРОКОЙ, что и выгруженный: арена рисуется одним
          // вызовом, поэтому «не рисовать чанк» выражается только через его строку — и выражается
          // бесплатно, потому что строка и так пишется каждый кадр. Окно трёхмерно и вокруг камеры,
          // а видно из него меньше половины.
          if (options.cull && !chunk_is_visible(view_projection, offset, float(chunk_span), near_plane)) {
            continue;
          }
          ++profile.visible_rows;
          chunk_offsets[live.slot] = glm::vec4(offset, 1.0f);
        }
        write_buffer(base, "chunk_offsets", chunk_offsets.data(), chunk_offsets.size() * sizeof(glm::vec4));
      }

      // Сущности собираются заново каждый кадр и СРАЗУ в системе чанка камеры: их немного, поэтому
      // смещение применяется здесь, на процессоре, и шейдеру не нужны ни слот, ни таблица.
      //
      // СОЕДИНЕНИЕ С ПАМЯТЬЮ ПРОИСХОДИТ ЗДЕСЬ ЖЕ, каждый кадр, из (выводимое + склад). Хранить
      // «уже соединённое» было бы вторым представлением того же, и оно однажды разъехалось бы со
      // складом; а так соединение остаётся ФУНКЦИЕЙ, и это ровно то свойство, которое проверяется.
      const auto props_start = std::chrono::steady_clock::now();
      prop_instances.clear();
      dropped_props = 0;
      nearest_found = false;
      nearest_distance = 0.0f;
      for (const auto& [key, list] : chunk_props) {
        const auto offset = chunk_offset(key, observer.key, chunk_span);
        memory.join(key, list, visible);
        for (const auto& entry : visible) {
          if (prop_instances.size() >= prop_instance_limit) {
            ++dropped_props;
            continue;
          }
          const auto& prop = *entry.prop;
          gpu_prop instance;
          for (uint32_t axis = 0; axis < 3; ++axis) {
            instance.position[axis] = offset[axis] + float(prop.position[axis]);
            instance.normal[axis] = float(prop.normal[axis]);
          }
          instance.scale = float(prop.size);
          // Род, пометка и поворот в одном слове. Пометка — это ПАМЯТЬ, а не свойство мира, поэтому
          // она приезжает из склада; поворот выводится из ИМЕНИ вехи (ключ чанка плюс номер попытки),
          // а не из её позиции — позиция здесь задана относительно чанка камеры, и хеш от неё
          // проворачивал бы веху при каждом переходе наблюдателя в соседний чанк.
          instance.kind =
            pack_prop_kind(prop.kind, entry.delta.marked, prop_spin_bits(key, prop.origin));
          prop_instances.push_back(instance);

          const glm::vec3 to_prop = glm::vec3(instance.position[0], instance.position[1], instance.position[2]) -
                                    camera.position;
          const float distance = glm::length(to_prop);
          if (!nearest_found || distance < nearest_distance) {
            nearest_found = true;
            nearest_distance = distance;
            nearest_id = prop_id{key, prop.origin};
            nearest_marked = entry.delta.marked;
          }
        }
      }
      write_buffer(base, "prop_instances", prop_instances.data(), prop_instances.size() * sizeof(gpu_prop));
      profile.add(frame_phase::props,
                  std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - props_start).count());

      // Взаимодействие идёт ПОСЛЕ сборки кадра, потому что «ближайшая» известна только после неё, и
      // изменение склада увидит следующий кадр — так же, как его увидит вернувшийся чанк.
      static constexpr float reach = 12.0f;
      if (!options.scene && nearest_found && nearest_distance <= reach) {
        if (pressed_once("collect", 8)) {
          memory.take(nearest_id);
        }
        if (pressed_once("mark", 9)) {
          memory.mark(nearest_id);
        }
      }

      // Линии: забрать готовый список, при уходе камеры или смене зерна попросить новый.
      if (options.lines) {
        const glm::dvec3 world_observer = absolute_position(observer, chunk_span);
        bool busy = false;
        {
          const std::lock_guard guard(line_box->lock);
          if (line_box->ready) {
            world_lines = std::move(line_box->lines);
            line_box->ready = false;
          }
          busy = line_box->busy;
        }
        if (!busy &&
            (!line_requested || line_seed != seed ||
             glm::length(world_observer - line_anchor) > options.lines_refresh)) {
          {
            const std::lock_guard guard(line_box->lock);
            line_box->busy = true;
          }
          streamer->submit([box = line_box, provider = options.lines, seed, world_observer] {
            std::vector<debug_line> lines = provider(seed, world_observer);
            const std::lock_guard guard(box->lock);
            box->lines = std::move(lines);
            box->ready = true;
            box->busy = false;
          });
          line_anchor = world_observer;
          line_seed = seed;
          line_requested = true;
        }
      }
      line_vertices.clear();
      const glm::dvec3 origin = absolute_position({observer.key, {}}, chunk_span);
      if (controlled.triangles.size() > line_vertex_limit / 3) {
        utils::error{}("GN03 scene: {} triangles exceed the shared vertex limit of {}",
                       controlled.triangles.size(), line_vertex_limit / 3);
      }
      for (const auto& triangle : controlled.triangles) {
        const auto colour = std::bit_cast<float>(triangle.colour);
        for (const auto& point : triangle.points) line_vertices.emplace_back(glm::vec3(point - origin), colour);
      }
      const auto triangle_count = uint32_t(line_vertices.size());
      if (lines_mode > 0) {
        for (const debug_line& line : world_lines) {
          if (line_vertices.size() + 2 > line_vertex_limit) break;
          const float colour = std::bit_cast<float>(line.colour);
          line_vertices.emplace_back(glm::vec3(line.a - origin), colour);
          line_vertices.emplace_back(glm::vec3(line.b - origin), colour);
        }
      }
      if (!line_vertices.empty()) {
        write_buffer(base, "line_vertices", line_vertices.data(), line_vertices.size() * sizeof(glm::vec4));
      }
      const uint32_t line_count = uint32_t(line_vertices.size()) - triangle_count;
      const VkDrawIndirectCommand triangle_command{triangle_count, 1u, 0u, 0u};
      const VkDrawIndirectCommand line_command{line_count, 1u, triangle_count, 0u};
      const VkDrawIndirectCommand line_xray_command{lines_mode == 2 ? line_count : 0u, 1u, triangle_count, 0u};
      base.write_constant_data(base.find_constant("triangle_draw"), triangle_command);
      base.write_constant_data(base.find_constant("line_draw"), line_command);
      base.write_constant_data(base.find_constant("line_xray_draw"), line_xray_command);

      camera_block block{};
      block.view_projection = view_projection;
      block.inverse_view_projection = glm::inverse(block.view_projection);
      block.camera_position = glm::vec4(camera.position, 1.0f);
      block.sun_direction = glm::vec4(glm::normalize(glm::vec3(0.42f, 0.70f, 0.28f)), 0.0f);
      block.sky_colour = glm::vec4(0.52f, 0.62f, 0.78f, 1.0f);
      // Дальность видимости — из окна чанков: туман обязан прятать ровно ту границу, за которой
      // геометрии нет. Иначе на краю окна видно, как мир кончается ступенькой.
      const float view_distance = float(double(window_state.horizontal_radius) * chunk_span);
      block.params = glm::vec4(float(chunk_span), view_distance, float(mode), grid_visible ? 1.0f : 0.0f);
      block.viewport_near =
        glm::vec4(float(pending_width), float(pending_height), near_plane, float(options.chunk_cells));
      if (options.underwater) {
        // Всё ближе (r - 1) чанков от камеры по каждой оси лежит в чанках окна при любом
        // положении камеры в её чанке, а последний слой окна остаётся запасом на подгрузку.
        const double inner = double(std::min(window_state.horizontal_radius,
                                              window_state.vertical_radius) - 1) * chunk_span;
        float fog_end = options.fog_distance > 0.0f
          ? std::min(options.fog_distance, float(inner)) : float(inner);
        if (controlled.fog_distance) {
          const auto eye = chunk_offset(observer.key, window_state.centre, chunk_span) + glm::vec3(observer.position);
          const glm::vec3 extent(float(window_state.horizontal_radius) * float(chunk_span),
                                 float(window_state.vertical_radius) * float(chunk_span),
                                 float(window_state.horizontal_radius) * float(chunk_span));
          const auto edge = glm::min(extent + eye, extent + glm::vec3(chunk_span) - eye);
          const float covered = std::max(1.0f, std::min({edge.x, edge.y, edge.z}) - float(options.cell_size));
          fog_end = std::clamp(*controlled.fog_distance, 1.0f, covered);
        }
        block.atmosphere[0] = glm::vec4(options.water_colour[0], options.water_colour[1],
                                        options.water_colour[2], 1.0f);
        block.atmosphere[1] = glm::vec4(0.7f * fog_end, fog_end, options.lamp_range, controlled.lamp.value_or(options.lamp));
        block.atmosphere[2] = glm::vec4(options.ambient, options.fog_density, 0.0f, 0.0f);
      }
      block.atmosphere[2].z = options.rock_palette ? 1.0f : 0.0f;
      write_buffer(base, "camera_buffer", &block, sizeof(block));

      const VkDrawIndirectCommand surface_command{controlled.draw_chunks ? uint32_t(arena.high_water()) : 0u, 1u, 0u, 0u};
      base.write_constant_data(base.find_constant("surface_draw"), surface_command);
      // Двенадцать вершин на веху, экземпляров — сколько сущностей в окне.
      const VkDrawIndirectCommand prop_command{12u, controlled.draw_chunks ? uint32_t(prop_instances.size()) : 0u, 0u, 0u};
      base.write_constant_data(base.find_constant("prop_draw"), prop_command);
      base.update_event();

      const auto world_camera = absolute_position(observer, chunk_span);
      const auto stats = streamer->stats();
      const auto seconds = std::chrono::duration<double>(now - start_time).count();
      std::vector<std::string> detail{
        std::format("chunk {} m, window {}x{}x{} chunks", chunk_span, window_state.horizontal_radius * 2 + 1,
                    window_state.vertical_radius * 2 + 1, window_state.horizontal_radius * 2 + 1),
        std::format("chunks present {}, pending {}, in flight {}", stats.present, stats.pending, stats.in_flight),
        std::format("chunk cost {:.1f} ms, {} generated in {:.1f} s", stats.last_milliseconds, stats.generated,
                    seconds),
        std::format("arena {}/{} vertices, holes {}, drawn {}", arena.used(), arena.capacity(),
                    arena.hole_vertices(), arena.high_water()),
        std::format("densest chunk {} vertices, waiting for room {} (rejected {})", stats.largest_chunk_vertices,
                    postponed.size(), rejected_chunks),
        std::format("entities {} in {} chunks{}", prop_instances.size(), chunk_props.size(),
                    dropped_props != 0 ? std::format(", {} over the buffer", dropped_props) : std::string{}),
        // Склад памяти: сколько сущностей мир помнит ИЗМЕНЁННЫМИ. Это же и размер сохранения.
        std::format("world memory {} entries; nearest {}", memory.size(),
                    nearest_found && nearest_distance <= reach
                      ? std::format("{:.1f} m, chunk {} {} {} #{}{} (F take, R mark)", nearest_distance,
                                    nearest_id.chunk.x, nearest_id.chunk.y, nearest_id.chunk.z,
                                    nearest_id.origin, nearest_marked ? ", marked" : "")
                      : std::string("out of reach")),
        // Мировое место камеры собирается из ключа и локального смещения: сама камера мировых
        // координат не хранит вовсе.
        std::format("view {} | seed {} | chunk {} {} {} | camera {:.0f} {:.0f} {:.0f}", mode_names[mode], seed,
                    observer.key.x, observer.key.y, observer.key.z, world_camera.x, world_camera.y,
                    world_camera.z),
      };
      if (options.lines) {
        static constexpr std::array<const char*, 3> line_modes{"off", "depth", "x-ray"};
        bool updating = false;
        {
          const std::lock_guard guard(line_box->lock);
          updating = line_box->busy;
        }
        detail.push_back(std::format("lines {} ({}){} | L mode", world_lines.size(), line_modes[lines_mode],
                                     updating ? ", updating" : ""));
      }
      if (!tunables.empty()) {
        const auto& current = tunables[setting];
        detail.push_back(std::format("{} = {:.3f} [{:.2f}..{:.2f}] {}", current.range.name, current.value,
                                     current.range.minimum, current.range.maximum,
                                     settings_dirty ? "(Enter to apply)" : ""));
      }
      if (!controlled.status.empty()) detail.insert(detail.begin(), controlled.status);
      overlay.set_detail_lines(detail);

      {
        const phase_clock clock(profile, frame_phase::overlay);
        const uint64_t delta_us = uint64_t(std::max(dt, 1.0e-6f) * 1.0e6f);
        const uint64_t stamp_us = uint64_t(seconds * 1.0e6);
        overlay.update(delta_us, stamp_us);
        write_overlay(base, overlay, overlay_visible && controlled.draw_overlay);
      }

      {
        const phase_clock clock(profile, frame_phase::submit);
        if (scene_upload) scene_upload(base, observer, pending_width, pending_height);
        context.prepare();
        context.draw();
        base.submit_frame();
        capture.after_submit(base);
      }
      arena.advance_frame();
      if (gpu_profiler.has_results()) {
        gpu.add(gpu_profiler.passes(), gpu_profiler.frame_milliseconds());
      }

      // Кадр целиком — БЕЗ ожидания темпа: пейсер спит ровно столько, сколько кадр не отработал, и
      // включать его сон в цену кадра значило бы получить ровно 16.6 мс всегда.
      {
        const double whole =
          std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - frame_start).count();
        profile.add(frame_phase::whole, whole);
        ++profile.frames;
        profile.count(whole);
        profile.over_budget += whole > 16.6 ? 1 : 0;
        if (options.realtime_flight && options.flight_speed > 0.0) {
          if (!flight_started) {
            bool loaded = true;
            for (int64_t z = -initial_window.horizontal_radius; z <= initial_window.horizontal_radius; ++z)
              for (int64_t y = -initial_window.vertical_radius; y <= initial_window.vertical_radius; ++y)
                for (int64_t x = -initial_window.horizontal_radius; x <= initial_window.horizontal_radius; ++x)
                  loaded &= streamer->present({initial_window.centre.x + x, initial_window.centre.y + y, initial_window.centre.z + z});
            if (loaded) {
              flight_started = true;
              flight_began = std::chrono::steady_clock::now();
              near_ready_seconds = std::chrono::duration<double>(flight_began - loading_began).count();
            }
          }
          bool missing = false;
          for (int z = -2; z <= 2; ++z) for (int y = -2; y <= 2; ++y) for (int x = -2; x <= 2; ++x) {
            missing |= !streamer->present({observer.key.x + x, observer.key.y + y, observer.key.z + z});
          }
          if (flight_started) {
            ++ready_flight_frames;
            holed_flight_frames += missing;
            active_over_budget += whole > 16.6;
            active_frame_ms += whole;
            active_frame_samples.push_back(whole);
            active_worst_ms = std::max(active_worst_ms, whole);
          }
        }
        profile.final_used = arena.used();
        profile.final_holes = arena.hole_vertices();
        profile.final_drawn = arena.high_water();
        profile.final_postponed = postponed.size();
        profile.rejections = rejected_chunks;
        if (whole > profile.worst_frame) {
          profile.worst_frame = whole;
          profile.holes_at_worst = arena.hole_vertices();
          profile.drawn_at_worst = arena.high_water();
        }
      }
      pacer.wait();

      ++drawn_frames;
      if (options.frames != 0 && drawn_frames >= options.frames) {
        if (options.screenshot.empty() || captured) break;
        if (!capture_requested) {
          if (!capture.request()) utils::error{}("GN03 viewer: the frame capture refused the request for '{}'", options.screenshot);
          capture_requested = true;
        }
      }
    }

    vk::Device(device).waitIdle();
    profile.report();
    if (options.realtime_flight && options.flight_speed > 0.0) {
      const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - flight_began).count();
      utils::info("GN03 real flight: {:.1f} m in {:.3f} s ({:.2f} m/s), initial window {:.3f} s, {} of {} later frames with a hole",
                  flight_distance, seconds, flight_distance / std::max(seconds, 1e-9), near_ready_seconds,
                  holed_flight_frames, ready_flight_frames);
      std::sort(active_frame_samples.begin(), active_frame_samples.end());
      const auto percentile = [&](double p) {
        return active_frame_samples.empty() ? 0.0 : active_frame_samples[size_t(p * double(active_frame_samples.size()-1))];
      };
      utils::info("GN03 active frame percentiles: p50 {:.3f}, p95 {:.3f}, p99 {:.3f} ms",percentile(0.5),percentile(0.95),percentile(0.99));
      utils::info("GN03 active flight frames: {} over budget, {:.3f} ms average, {:.3f} ms worst",
                  active_over_budget, active_frame_ms / std::max<size_t>(1, ready_flight_frames), active_worst_ms);
    }
    gpu.report();
    if (!options.dump_path.empty()) {
      dump_scene(base, options.dump_path);
      utils::info("GN03 viewer: frame saved to '{}'", options.dump_path);
    }
    base.dump_cache_on_disk(cache_path);
    streamer.reset();
  }

  vk::Instance(instance).destroy(surface_handle);
  input::destroy(window);
  vk::Device(device).destroy();
  painter::destroy_debug_messenger(instance, messenger);
  vk::Instance(instance).destroy();
  return exit_code;
}

} // namespace devils_engine::gn03
