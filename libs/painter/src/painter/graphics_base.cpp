#include "devils_engine/utils/log.h"
#include "devils_engine/utils/numeric.h"
#include <cmath>
#include <limits>

#include <devils_engine/catalogue/logging.h>

#include "auxiliary.h"
#include "devils_engine/demiurg/resource_system.h"
#include "devils_engine/utils/fileio.h"
#include "graphics_base.h"
#include "gpu_timing.h"
#include "makers.h"
#include "pipeline_cache_resource.h"
#include "vulkan_header.h"

namespace devils_engine {
namespace painter {

void graphics_base::set_shader_source(const demiurg::resource_system* reg, std::string prefix) {
  config_reg_ = reg;
  shader_prefix_ = std::move(prefix);
}

void graphics_base::set_shader_source_filesystem(std::string prefix) {
  shader_filesystem_prefix_ = std::move(prefix);
  if (!shader_filesystem_prefix_.empty() && shader_filesystem_prefix_.back() != '/' && shader_filesystem_prefix_.back() != '\\') {
    shader_filesystem_prefix_.push_back('/');
  }
}

void graphics_base::set_startup_graph(std::string name) {
  startup_graph_ = std::move(name);
  resident_graphs_.clear();
  if (!startup_graph_.empty()) {
    resident_graphs_.push_back(startup_graph_);
  }
}

void graphics_base::add_resident_graph(std::string name) {
  if (!name.empty()) {
    resident_graphs_.push_back(std::move(name));
  }
}

void graphics_base::set_resident_graphs(std::vector<std::string> names) {
  resident_graphs_ = std::move(names);
}

bool graphics_base::is_graph_active(const uint32_t i) const {
  return !graph_filtered_ || graph_active_mask_.test(i);
}

bool graphics_base::is_resource_active(const uint32_t i) const {
  return !graph_filtered_ || resource_active_mask_.test(i);
}

bool graphics_base::is_descriptor_active(const uint32_t i) const {
  return !graph_filtered_ || descriptor_active_mask_.test(i);
}

graphics_ctx::graphics_ctx() noexcept : base(nullptr), assets(nullptr), gpu_profiler(nullptr) {}

void graphics_ctx::set_gpu_profiler(gpu_timestamp_profiler* profiler) noexcept {
  gpu_profiler = profiler;
}

// resource::usage_mask хранит Vulkan usage как uint32_t (сюда кастятся vk::Buffer/ImageUsageFlags
// в create_resources). Ловим момент, когда базовые usage-флаги перестанут влезать в 32 бита
// (напр. переход на VkImageUsageFlagBits2 — 64-битный): тогда usage_mask нужно расширять.
static_assert(sizeof(VkImageUsageFlags) == 4, "VkImageUsageFlags больше 32 бит — расширить resource::usage_mask");
static_assert(sizeof(VkBufferUsageFlags) == 4, "VkBufferUsageFlags больше 32 бит — расширить resource::usage_mask");

// ImageView нужен ТОЛЬКО если usage образа поддерживает view (sampled / storage / любой attachment).
// Образ, который лишь копируют или блитят (TRANSFER_SRC/DST, например снимок кадра для readback),
// вида не получает: vkCmdCopyImage/vkCmdBlitImage берут сам образ, а создание вида нарушает спеку
// (VUID-VkImageViewCreateInfo-image-04441). subresourceRange сохраняется всё равно — по нему ставятся барьеры.
static bool image_usage_needs_view(const uint32_t usage_mask) {
  constexpr vk::ImageUsageFlags view_capable_usage =
    vk::ImageUsageFlagBits::eSampled | vk::ImageUsageFlagBits::eStorage |
    vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eDepthStencilAttachment |
    vk::ImageUsageFlagBits::eInputAttachment | vk::ImageUsageFlagBits::eTransientAttachment;
  return bool(static_cast<vk::ImageUsageFlags>(usage_mask) & view_capable_usage);
}

static size_t buffer_suballocation_alignment(const VkPhysicalDevice physical_device, const uint32_t usage_mask) {
  if (physical_device == VK_NULL_HANDLE) {
    return 1;
  }

  const auto props = vk::PhysicalDevice(physical_device).getProperties();
  size_t alignment = 1;

  const auto has_usage = [usage_mask](const VkBufferUsageFlags bit) noexcept {
    return (usage_mask & uint32_t(bit)) != 0;
  };

  if (has_usage(VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT)) {
    alignment = std::max(alignment, size_t(props.limits.minUniformBufferOffsetAlignment));
  }
  if (has_usage(VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)) {
    alignment = std::max(alignment, size_t(props.limits.minStorageBufferOffsetAlignment));
  }
  if (has_usage(VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT) || has_usage(VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT)) {
    alignment = std::max(alignment, size_t(props.limits.minTexelBufferOffsetAlignment));
  }

  return std::max<size_t>(alignment, 1);
}

graphics_base::graphics_base(VkInstance instance, VkDevice device, VkPhysicalDevice physical_device, enum presentation_engine_type presentation_engine_type) noexcept : instance(instance),
                                                                                                                                                                        device(device),
                                                                                                                                                                        physical_device(physical_device),
                                                                                                                                                                        surface(VK_NULL_HANDLE),
                                                                                                                                                                        cache(VK_NULL_HANDLE),
                                                                                                                                                                        command_pool(VK_NULL_HANDLE),
                                                                                                                                                                        descriptor_pool(VK_NULL_HANDLE),
                                                                                                                                                                        swapchain(VK_NULL_HANDLE),
                                                                                                                                                                        allocator(VK_NULL_HANDLE),
                                                                                                                                                                        presentation_engine_type(presentation_engine_type),
                                                                                                                                                                        current_presentable_state(static_cast<uint32_t>(vk::Result::eSuccess)),
                                                                                                                                                                        swapchain_slot(invalid_resource_slot),
                                                                                                                                                                        swapchain_counter_index(invalid_resource_slot),
                                                                                                                                                                        per_frame_counter_index(invalid_resource_slot),
                                                                                                                                                                        per_update_counter_index(invalid_resource_slot),
                                                                                                                                                                        frames_in_flight_constant_value_index(invalid_resource_slot),
                                                                                                                                                                        current_render_graph_index(invalid_resource_slot),
                                                                                                                                                                        swapchain_image_semaphore(invalid_resource_slot),
                                                                                                                                                                        finish_rendering_semaphore(invalid_resource_slot),
                                                                                                                                                                        computed_current_frame_index(invalid_resource_slot),
                                                                                                                                                                        swapchain_image_size(std::make_tuple(640, 480)),
                                                                                                                                                                        desirable_present_mode(physical_device_present_mode::values::fifo),
                                                                                                                                                                        fallback_present_mode(physical_device_present_mode::values::fifo) {}

void graphics_base::set_present_mode(const physical_device_present_mode::values desirable, const physical_device_present_mode::values fallback) noexcept {
  desirable_present_mode = desirable;
  fallback_present_mode = fallback;
}

graphics_base::~graphics_base() noexcept {
  if (device == VK_NULL_HANDLE) {
    return;
  }

  vk::Device dev(device);
  //dev.waitIdle();

  wait_all_fences();

  clear_render_graph();
  clear_descriptors();
  if (allocator != VK_NULL_HANDLE) {
    clear_resources();
    vma::Allocator(allocator).destroy();
    allocator = VK_NULL_HANDLE;
  }
  clear_semaphores();

  for (auto& f : fences) {
    dev.destroy(f);
  }
  if (command_pool != VK_NULL_HANDLE) {
    dev.destroy(command_pool);
  }
  if (descriptor_pool != VK_NULL_HANDLE) {
    dev.destroy(descriptor_pool);
  }
  if (swapchain != VK_NULL_HANDLE) {
    dev.destroy(swapchain);
  }
  if (cache != VK_NULL_HANDLE) {
    dev.destroy(cache);
  }
}

gpu_memory_statistics graphics_base::memory_statistics() const {
  return read_memory_statistics(allocator, physical_device);
}

void graphics_base::create_allocator(const size_t preferred_heap_block) {
  vma::VulkanFunctions fns = make_functions();

  // аллокатор
  vma::AllocatorCreateInfo aci{};
  aci.instance = instance;
  aci.physicalDevice = physical_device;
  aci.device = device;
  aci.vulkanApiVersion = VK_API_VERSION_1_0;
  aci.pVulkanFunctions = &fns;
  aci.preferredLargeHeapBlockSize = preferred_heap_block;

  allocator = vma::createAllocator(aci);
}

void graphics_base::create_command_pool(graphics_queue graphics) {
  this->graphics = std::move(graphics);

  vk::CommandPoolCreateInfo cpci{};
  cpci.flags = vk::CommandPoolCreateFlagBits::eResetCommandBuffer;
  cpci.queueFamilyIndex = this->graphics.family_index();
  command_pool = vk::Device(device).createCommandPool(cpci);
  set_name(device, vk::CommandPool(command_pool), "graphics_base.command_pool");
}

void graphics_base::create_descriptor_pool() {
  // их наверное можно посчитать
  const vk::DescriptorPoolSize sizes[] = {
    vk::DescriptorPoolSize(vk::DescriptorType::eSampledImage, 256),
    vk::DescriptorPoolSize(vk::DescriptorType::eStorageBuffer, 256),
    vk::DescriptorPoolSize(vk::DescriptorType::eStorageImage, 256),
    vk::DescriptorPoolSize(vk::DescriptorType::eUniformBuffer, 256),
    vk::DescriptorPoolSize(vk::DescriptorType::eInputAttachment, 256),
    vk::DescriptorPoolSize(vk::DescriptorType::eCombinedImageSampler, 256),
    vk::DescriptorPoolSize(vk::DescriptorType::eSampler, 256),
    vk::DescriptorPoolSize(vk::DescriptorType::eStorageTexelBuffer, 256),
    vk::DescriptorPoolSize(vk::DescriptorType::eUniformTexelBuffer, 256),
  };

  vk::DescriptorPoolCreateInfo dpci{};
  dpci.maxSets = 256;
  dpci.poolSizeCount = sizeof(sizes) / sizeof(sizes[0]);
  dpci.pPoolSizes = sizes;

  descriptor_pool = vk::Device(device).createDescriptorPool(dpci);
  set_name(device, vk::DescriptorPool(descriptor_pool), "graphics_base.descriptor_pool");
}

void graphics_base::get_or_create_pipeline_cache(const std::string& path) {
  std::vector<uint8_t> initial_mem;
  // Кэш пайплайнов: нет файла или не читается — начать с пустого.
  if (auto cached = file_io::read<uint8_t>(path)) {
    initial_mem = std::move(*cached);
  }

  vk::PipelineCacheCreateInfo pcci{};
  pcci.initialDataSize = initial_mem.size();
  pcci.pInitialData = initial_mem.data();

  cache = vk::Device(device).createPipelineCache(pcci);
}

void graphics_base::get_or_create_pipeline_cache(const demiurg::resource_system* reg, const std::string& id) {
  vk::PipelineCacheCreateInfo pcci{};

  const auto* res = reg != nullptr ? reg->get<pipeline_cache_resource>(id) : nullptr;
  if (res != nullptr && !res->memory.empty()) {
    pcci.initialDataSize = res->memory.size();
    pcci.pInitialData = res->memory.data();
    DE_LOG(catalogue::log_domain::render, flow, "graphics_base: pipeline cache seeded from resource '{}' ({} bytes)", id, res->memory.size());
  } else {
    DE_LOG(catalogue::log_domain::render, flow, "graphics_base: pipeline cache resource '{}' not present, creating empty", id);
  }

  cache = vk::Device(device).createPipelineCache(pcci);
}

void graphics_base::set_shader_cache_directory(std::string path) {
  shader_compiler_.set_cache_directory(std::move(path));
}

void graphics_base::dump_cache_on_disk(const std::string& path) const {
  if (cache == VK_NULL_HANDLE) {
    return;
  }

  const auto data = vk::Device(device).getPipelineCacheData(cache);
  const bool res = file_io::write(data, path);
  if (!res) {
    utils::warn("Could not write pipeline cache '{}' on disk", path);
  }
}

void graphics_base::set_surface(VkSurfaceKHR surface, const uint32_t width, const uint32_t height) {
  this->surface = surface;
  // когда мы вызываем эту команду? думаю что ее нужно просто переделать в set_surface
  this->swapchain_image_size = std::make_tuple(width, height);
}

static double mix(const double x, const double y, const double a) {
  return x * (1.0 - a) + y * a;
}

static uint16_t float2half_rn(float a) {
  uint32_t ia = std::bit_cast<uint32_t>(a);
  uint16_t ir = (ia >> 16) & 0x8000;

  if ((ia & 0x7f800000) == 0x7f800000) {
    if ((ia & 0x7fffffff) == 0x7f800000) {
      ir |= 0x7c00; /* infinity */
    } else {
      ir |= 0x7e00 | ((ia >> (24 - 11)) & 0x1ff); /* NaN, quietened */
    }
  } else if ((ia & 0x7f800000) >= 0x33000000) {
    const auto shift = static_cast<int>((ia >> 23) & 0xff) - 127;
    if (shift > 15) {
      ir |= 0x7c00; /* infinity */
    } else {
      ia = (ia & 0x007fffff) | 0x00800000; /* extract mantissa */
      if (shift < -14) {                   /* denormal */
        ir |= ia >> (-1 - shift);
        ia = ia << (32 - (-1 - shift));
      } else { /* normal */
        ir |= ia >> (24 - 11);
        ia = ia << (32 - (24 - 11));
        ir = ir + ((14 + shift) << 10);
      }
      /* IEEE-754 round to nearest of even */
      if ((ia > 0x80000000) || ((ia == 0x80000000) && (ir & 1))) {
        ++ir;
      }
    }
  }
  return ir;
}

static std::tuple<size_t, size_t> populate_dispatch3(const std::span<uint32_t>& memory, const std::span<const double>& values) {
  memory[0] = 0 < values.size() ? uint32_t(values[0]) : 0u;
  memory[1] = 1 < values.size() ? uint32_t(values[1]) : 0u;
  memory[2] = 2 < values.size() ? uint32_t(values[2]) : 0u;
  return std::make_tuple(3 * sizeof(uint32_t), 3);
}

static std::tuple<size_t, size_t> populate_draw4(const std::span<uint32_t>& memory, const std::span<const double>& values) {
  memory[0] = 0 < values.size() ? uint32_t(values[0]) : 0u;
  memory[1] = 1 < values.size() ? uint32_t(values[1]) : 0u;
  memory[2] = 2 < values.size() ? uint32_t(values[2]) : 0u;
  memory[3] = 3 < values.size() ? uint32_t(values[3]) : 0u;
  return std::make_tuple(4 * sizeof(uint32_t), 4);
}

static std::tuple<size_t, size_t> populate_indexed5(const std::span<uint32_t>& memory, const std::span<const double>& values) {
  memory[0] = 0 < values.size() ? uint32_t(values[0]) : 0u;
  memory[1] = 1 < values.size() ? uint32_t(values[1]) : 0u;
  memory[2] = 2 < values.size() ? uint32_t(values[2]) : 0u;
  memory[3] = 3 < values.size() ? std::bit_cast<uint32_t>(int32_t(values[3])) : 0u;
  memory[4] = 4 < values.size() ? uint32_t(values[4]) : 0u;
  return std::make_tuple(5 * sizeof(uint32_t), 5);
}

static std::tuple<size_t, size_t> populate_d32s8(const std::span<uint32_t>& memory, const std::span<const double>& values) {
  const float depth = 0 < values.size() ? float(values[0]) : 0.0f;
  const uint32_t stencil = 1 < values.size() ? uint32_t(values[1]) : 0u;
  memory[0] = std::bit_cast<uint32_t>(depth);
  memory[1] = stencil;
  return std::make_tuple(2 * sizeof(uint32_t), 2);
}

static std::tuple<size_t, size_t> populate_d24s8(const std::span<uint32_t>& memory, const std::span<const double>& values) {
  const float depth = 0 < values.size() ? float(values[0]) : 0.0f;
  const uint32_t stencil = 1 < values.size() ? uint32_t(values[1]) : 0u;
  const uint32_t depth24 = uint32_t(depth * 16777215.0f); // clamp [0,1]
  const uint32_t stencil8 = stencil & 0xFF;
  memory[0] = (depth24 << 0) | (stencil8 << 24);
  return std::make_tuple(1 * sizeof(uint32_t), 2);
}

static std::tuple<size_t, size_t> populate_d16s8(const std::span<uint32_t>& memory, const std::span<const double>& values) {
  const double depth = 0 < values.size() ? double(values[0]) : 0.0;
  const uint32_t stencil = 1 < values.size() ? uint32_t(values[1]) : 0u;
  const uint32_t depth16 = uint32_t(depth * double(UINT16_MAX)); // clamp [0,1]
  const uint32_t stencil8 = stencil & 0xFF;
  memory[0] = (depth16 << 0) | (stencil8 << 16);
  return std::make_tuple(1 * sizeof(uint32_t), 2);
}

static std::tuple<size_t, size_t> put_values(const std::span<uint32_t>& memory, const std::span<const format::values>& layout, const std::span<const double>& values) {
  size_t offset = 0;
  size_t counter = 0;
  auto cur_memory = memory;
  for (const auto fmt : layout) {
    if (counter >= values.size()) {
      break;
    }

    cur_memory = std::span(memory.begin() + (offset / sizeof(uint32_t)), memory.end());

    if (fmt == format::pad1) {
      offset += 1 * sizeof(uint32_t);
      //counter += 1; // ?
      continue;
    }

    if (fmt == format::pad2) {
      offset += 2 * sizeof(uint32_t);
      //counter += 2; // ?
      continue;
    }

    if (fmt == format::pad3) {
      offset += 3 * sizeof(uint32_t);
      //counter += 3; // ?
      continue;
    }

    if (fmt == format::dispatch3) {
      const auto [add_offset, add_counter] = populate_dispatch3(cur_memory, values);
      offset += add_offset;
      counter += add_counter;
      continue;
    }

    if (fmt == format::draw4) {
      const auto [add_offset, add_counter] = populate_draw4(cur_memory, values);
      offset += add_offset;
      counter += add_counter;
      continue;
    }

    if (fmt == format::indexed5) {
      const auto [add_offset, add_counter] = populate_indexed5(cur_memory, values);
      offset += add_offset;
      counter += add_counter;
      continue;
    }

    const uint32_t vk_fmt = format::to_vulkan_format(fmt);

    if (vk_fmt == VK_FORMAT_D32_SFLOAT_S8_UINT) {
      const auto [add_offset, add_counter] = populate_d32s8(cur_memory, values);
      offset += add_offset;
      counter += add_counter;
      continue;
    }

    if (vk_fmt == VK_FORMAT_D24_UNORM_S8_UINT) {
      const auto [add_offset, add_counter] = populate_d24s8(cur_memory, values);
      offset += add_offset;
      counter += add_counter;
      continue;
    }

    if (vk_fmt == VK_FORMAT_D16_UNORM_S8_UINT) {
      const auto [add_offset, add_counter] = populate_d16s8(cur_memory, values);
      offset += add_offset;
      counter += add_counter;
      continue;
    }

    const uint32_t channels = format_channel_count(vk_fmt);
    const uint32_t elem_size = format_element_size(vk_fmt, format::to_vulkan_aspect(fmt));
    // alignof(vec4) == 16, alignof(vec3) == 16, alignof(vec2) == 8, alignof(vec1) == 4
    //const uint32_t final_elem_size = elem_size == 12 ? 16 : std::max(elem_size, 4u);
    //const uint32_t local_aligment = (elem_size / channels) < 4 ? 1 : final_elem_size;

    // тут укладываем байт за байтом придерживаясь алигмента
    // с1с1с1с1 - должен попасть в отдельный uint ... нет для простоты пусть минимум будет 4 байта, то есть тут 4 uint =(
    // а с4с1с4с1 - попадут в 4 отдельных uint
    // а с4с1с2с1 - это 2 uint....

    // вообще что делать с форматами DEPTH & STENCIL?
    // как минимум я должен распаковать clear value

    constexpr auto min8 = std::numeric_limits<int8_t>::min();
    constexpr auto max8 = std::numeric_limits<int8_t>::max();
    constexpr auto min16 = std::numeric_limits<int16_t>::min();
    constexpr auto max16 = std::numeric_limits<int16_t>::max();

    if (elem_size / channels == sizeof(uint8_t)) {
      const auto el_type = format::element_type(fmt);
      switch (el_type) {
        case format_element_type::UNORM: {
          auto ptr = reinterpret_cast<uint8_t*>(&cur_memory[0]);
          for (uint32_t i = 0; i < channels && counter < values.size(); ++i, ++counter) {
            ptr[i] = uint8_t(std::round(double(UINT8_MAX) * std::clamp(values[counter], 0.0, 1.0)));
          }
          break;
        }
        case format_element_type::SNORM: {
          auto ptr = reinterpret_cast<int8_t*>(&cur_memory[0]);
          for (uint32_t i = 0; i < channels && counter < values.size(); ++i, ++counter) {
            double tmp = (std::clamp(values[counter], -1.0, 1.0) + 1.0) / 2.0;
            double val = mix(min8, max8, tmp);
            ptr[i] = int8_t(val);
          }
          break;
        }
        case format_element_type::UINT: {
          auto ptr = reinterpret_cast<uint8_t*>(&cur_memory[0]);
          for (uint32_t i = 0; i < channels && counter < values.size(); ++i, ++counter) {
            ptr[i] = uint8_t(values[counter]);
          }
          break;
        }
        case format_element_type::SINT: {
          auto ptr = reinterpret_cast<int8_t*>(&cur_memory[0]);
          for (uint32_t i = 0; i < channels && counter < values.size(); ++i, ++counter) {
            ptr[i] = int8_t(values[counter]);
          }
          break;
        }
        default: utils::error{}("Invalid format element type {} for {} byte element", static_cast<uint32_t>(el_type), elem_size / channels);
      }

      offset += 1 * sizeof(uint32_t);
      continue;
    }

    if (elem_size / channels == sizeof(uint16_t)) {
      const auto el_type = format::element_type(fmt);
      const uint32_t offset_count = (channels + 1) / 2;
      switch (el_type) {
        case format_element_type::UNORM: {
          uint32_t i = 0;
          for (uint32_t add = 0; add < offset_count; ++add) {
            for (; i < channels && counter < values.size(); ++i, ++counter) {
              auto ptr = reinterpret_cast<uint16_t*>(&cur_memory[add]);
              assert((i - 2 * add) < 2);
              ptr[(i - 2 * add)] = uint16_t(std::round(double(UINT16_MAX) * std::clamp(values[counter], 0.0, 1.0)));
            }
          }
          break;
        }
        case format_element_type::SNORM: {
          uint32_t i = 0;
          for (uint32_t add = 0; add < offset_count; ++add) {
            for (; i < channels && counter < values.size(); ++i, ++counter) {
              auto ptr = reinterpret_cast<int16_t*>(&cur_memory[add]);
              double tmp = (std::clamp(values[counter], -1.0, 1.0) + 1.0) / 2.0;
              double val = mix(min16, max16, tmp);
              assert((i - 2 * add) < 2);
              ptr[(i - 2 * add)] = int16_t(val);
            }
          }
          break;
        }
        case format_element_type::UINT: {
          uint32_t i = 0;
          for (uint32_t add = 0; add < offset_count; ++add) {
            for (; i < channels && counter < values.size(); ++i, ++counter) {
              auto ptr = reinterpret_cast<uint16_t*>(&cur_memory[add]);
              assert((i - 2 * add) < 2);
              ptr[(i - 2 * add)] = uint16_t(values[counter]);
            }
          }
          break;
        }
        case format_element_type::SINT: {
          uint32_t i = 0;
          for (uint32_t add = 0; add < offset_count; ++add) {
            for (; i < channels && counter < values.size(); ++i, ++counter) {
              auto ptr = reinterpret_cast<int16_t*>(&cur_memory[add]);
              assert((i - 2 * add) < 2);
              ptr[(i - 2 * add)] = int16_t(values[counter]);
            }
          }
          break;
        }
        case format_element_type::SFLOAT: {
          uint32_t i = 0;
          for (uint32_t add = 0; add < offset_count; ++add) {
            for (; i < channels && counter < values.size(); ++i, ++counter) {
              auto ptr = reinterpret_cast<uint16_t*>(&cur_memory[add]);
              assert((i - 2 * add) < 2);
              ptr[(i - 2 * add)] = float2half_rn(values[counter]);
            }
          }
          break;
        }
        default: utils::error{}("Invalid format element type {} for {} byte element", static_cast<uint32_t>(el_type), elem_size / channels);
      }

      offset += offset_count * sizeof(uint32_t);
      continue;
    }

    if (elem_size / channels == sizeof(uint32_t)) {
      const auto el_type = format::element_type(fmt);
      switch (el_type) {
        case format_element_type::UINT: {
          for (uint32_t i = 0, add = 0; i < channels && counter < values.size(); ++i, ++counter, ++add) {
            auto ptr = reinterpret_cast<uint32_t*>(&cur_memory[add]);
            *ptr = uint32_t(values[counter]);
          }
          break;
        }
        case format_element_type::SINT: {
          for (uint32_t i = 0, add = 0; i < channels && counter < values.size(); ++i, ++counter, ++add) {
            auto ptr = reinterpret_cast<int32_t*>(&cur_memory[add]);
            *ptr = int32_t(values[counter]);
          }
          break;
        }
        case format_element_type::SFLOAT: {
          for (uint32_t i = 0, add = 0; i < channels && counter < values.size(); ++i, ++counter, ++add) {
            auto ptr = reinterpret_cast<float*>(&cur_memory[add]);
            *ptr = float(values[counter]);
          }
          break;
        }
        default: utils::error{}("Invalid format element type {} for {} byte element", static_cast<uint32_t>(el_type), elem_size / channels);
      }

      offset += channels * sizeof(uint32_t);
      continue;
    }

    utils::error{}("Bad format? '{}'", format::to_string(fmt));
  }

  return std::make_tuple(offset, counter);
}

// вроде бы почти все сделал, нужно добавить тип pad
// нужно распределить на отдельные функции это дело
// + нужно сделать общую функцию где я принимаю на вход std::span<double>
// и запихиваю правильные данные в память как я это делаю здесь
void graphics_base::populate_constant_default_values() {
  for (const auto& c : constants) {
    auto spn = std::span(constants_memory[1].begin() + (c.offset / sizeof(uint32_t)), constants_memory[1].end());
    put_values(spn, c.layout, c.value);
  }

  // Parsed defaults must be usable by the first recorded frame. Runtime writes still go through
  // constants_memory[1] and become visible only at the explicit update_event() boundary.
  update_constant_memory();
}

buffer_frame graphics_base::get_current_buffer_resource_frame(const uint32_t res_index, const uint32_t counter_offset) const {
  if (res_index >= resources.size()) {
    return buffer_frame();
  }
  const auto& res = resources[res_index];
  if (role::is_image(res.role)) {
    return buffer_frame();
  }

  const auto& counter = DS_ASSERT_ARRAY_GET(counters, res.swap);
  const uint32_t cur_index = counter.get_value();
  const uint32_t buffering = res.compute_buffering(this);
  const auto& frame = res.handles[history_copy_index(cur_index, counter_offset, buffering)];

  const auto& res_cont = DS_ASSERT_ARRAY_GET(resource_containers, frame.index);

  buffer_frame bf;
  bf.name = res.name;
  bf.format = res.format;
  bf.role = res.role;
  bf.stride = res.size_hint;
  bf.sub = frame.subbuffer;
  bf.handle = std::bit_cast<VkBuffer>(res_cont.handle);
  bf.mapped = res_cont.mem_ptr; // first byte of VkBuffer

  return bf;
}

void graphics_base::invalidate_buffer_resource_frame(const uint32_t res_index, const uint32_t counter_offset) const {
  if (res_index >= resources.size()) {
    return;
  }
  const auto& res = resources[res_index];
  if (role::is_image(res.role)) {
    return;
  }
  const auto& counter = DS_ASSERT_ARRAY_GET(counters, res.swap);
  const uint32_t buffering = res.compute_buffering(this);
  const auto& frame = res.handles[history_copy_index(counter.get_value(), counter_offset, buffering)];
  const auto& cont = DS_ASSERT_ARRAY_GET(resource_containers, frame.index);
  if (cont.mem_ptr == nullptr) {
    return;
  }
  const auto result = vmaInvalidateAllocation(allocator, cont.alloc, frame.subbuffer.offset, frame.subbuffer.size);
  if (result != VK_SUCCESS) {
    utils::error{}("painter: invalidating host range of resource '{}' failed ({})", res.name, int(result));
  }
}

image_frame graphics_base::get_current_image_resource_frame(const uint32_t res_index, const uint32_t counter_offset) const {
  if (res_index >= resources.size()) {
    return image_frame();
  }
  const auto& res = resources[res_index];
  if (!role::is_image(res.role)) {
    return image_frame();
  }

  const auto& counter = DS_ASSERT_ARRAY_GET(counters, res.swap);
  const uint32_t cur_index = counter.get_value();
  const uint32_t buffering = res.compute_buffering(this);
  const auto& frame = res.handles[history_copy_index(cur_index, counter_offset, buffering)];

  VkImage img = VK_NULL_HANDLE;
  void* mem_ptr = nullptr;
  if (res.role == role::present) {
    img = swapchain_images[cur_index % buffering];
  } else {
    const auto& res_cont = DS_ASSERT_ARRAY_GET(resource_containers, frame.index);
    img = std::bit_cast<VkImage>(res_cont.handle);
    mem_ptr = res_cont.mem_ptr;
  }

  image_frame ifr;
  ifr.name = res.name;
  ifr.format = res.format;
  ifr.role = res.role;
  ifr.vk_format = res.format_hint;
  ifr.sub = frame.subimage;
  ifr.view = frame.view;
  ifr.handle = img;
  ifr.mapped = mem_ptr; // first byte of VkImage
  return ifr;
}

buffer_frame graphics_base::get_current_instance_resource_frame(const uint32_t pair_index, const uint32_t counter_offset) const {
  if (pair_index >= pairs.size()) {
    return buffer_frame();
  }

  const auto& pair = pairs[pair_index];
  const auto& dg = DS_ASSERT_ARRAY_GET(draw_groups, pair.draw_group);
  auto fr = get_current_buffer_resource_frame(dg.instances_buffer, counter_offset);
  fr.sub.offset = fr.sub.offset + pair.instance_offset;
  fr.sub.size = size_t(pair.max_size) * size_t(fr.stride);

  return fr;
}

buffer_frame graphics_base::get_current_indirect_resource_frame(const uint32_t pair_index, const uint32_t counter_offset) const {
  if (pair_index >= pairs.size()) {
    return buffer_frame();
  }

  const auto& pair = pairs[pair_index];
  const auto& dg = DS_ASSERT_ARRAY_GET(draw_groups, pair.draw_group);
  auto fr = get_current_buffer_resource_frame(dg.indirect_buffer, counter_offset);
  fr.sub.offset = fr.sub.offset + pair.indirect_offset;
  fr.sub.size = fr.stride;

  return fr;
}

bool graphics_base::wait_all_fences(const size_t timeout) const {
  // До первичного commit/create_fences submitted-кадров ещё нет. Vulkan запрещает
  // vkWaitForFences с fenceCount == 0; логически пустой набор уже полностью завершён.
  if (fences.empty()) {
    return true;
  }

  const auto res = vk::Device(device).waitForFences(fences.size(), reinterpret_cast<const vk::Fence*>(fences.data()), true, timeout);
  switch (res) {
    case vk::Result::eErrorDeviceLost:
    case vk::Result::eErrorOutOfDeviceMemory:
    case vk::Result::eErrorOutOfHostMemory:
    case vk::Result::eErrorUnknown:
    case vk::Result::eErrorValidationFailedEXT: utils::warn("'vkWaitForFences' returns '{}' in 'graphics_base'", vk::to_string(res)); break;
    default: break;
  }

  return res == vk::Result::eSuccess;
}

// ?
void graphics_base::resize_viewport(const uint32_t width, const uint32_t height) {
  swapchain_image_size = std::make_tuple(width, height);
  recreate_swapchain(width, height);
  recreate_screensize_resources(width, height);
  // История только screensize-ресурсов потеряна вместе с ними: чистим и переводим их
  // копии в read-only layout, иначе первый кадр после resize читает UNDEFINED-картинки. Фиксированная
  // temporal-история не пересоздавалась и должна пережить resize.
  initialize_temporal_resources(true);
  execution_graph.resize_viewport(this, width, height);
  // Кэши условных пассов уехали вместе с пересозданными ресурсами: забываем, что пассы их писали, иначе пасс
  // решит, что это поколение он уже сделал, и обнулённый ресурс останется пустым.
  reset_pass_execution_state();
  // все?
}

void graphics_base::recreate_pipelines() {
  execution_graph.recreate_pipeline(this);
}

// ?
void graphics_base::recreate_render_graph() {
}

void graphics_base::clear_render_graph() {
  execution_graph.clear();
}

void graphics_base::clear_resources() {
  vk::Device dev(device);
  vma::Allocator alc(allocator);

  for (auto& res : resources) {
    if (!role::is_image(res.role)) {
      continue;
    }

    const uint32_t buffering = res.compute_buffering(this);
    for (uint32_t i = 0; i < buffering; ++i) {
      dev.destroy(res.handles[i].view);
      // виды на уровни живут отдельно от вида на цепочку, поэтому уничтожаются отдельно
      for (auto& level_view : res.handles[i].level_views) {
        dev.destroy(level_view);
        level_view = VK_NULL_HANDLE;
      }
    }
  }

  for (auto& res_c : resource_containers) {
    if (res_c.mem_ptr != nullptr) {
      alc.unmapMemory(res_c.alloc);
    }

    if (res_c.is_image()) {
      alc.destroyImage(std::bit_cast<VkImage>(res_c.handle), res_c.alloc);
    } else {
      alc.destroyBuffer(std::bit_cast<VkBuffer>(res_c.handle), res_c.alloc);
    }
  }

  resources.clear();
  resource_containers.clear();
}

void graphics_base::clear_semaphores() {
  vk::Device dev(device);

  // Уничтожаем ВЕСЬ массив хэндлов, а не frames_in_flight: present-wait семафор (finish_rendering)
  // создаётся на все max_frames_in_flight слотов (индексация по образу свопчейна), и обрезка по
  // frames_in_flight оставляла бы хвост неосвобождённым (VUID-vkDestroyDevice). destroy(null) безопасен.
  for (auto& sem : semaphores) {
    for (auto& s : sem.handles) {
      dev.destroy(s);
      s = VK_NULL_HANDLE;
    }
  }

  semaphores.clear();
}

void graphics_base::clear_descriptors() {
  vk::Device dev(device);

  for (auto& set : descriptors) {
    dev.destroy(set.setlayout);
  }

  for (auto& s : samplers) {
    if (s.handle != VK_NULL_HANDLE) {
      dev.destroy(vk::Sampler(s.handle));
    }
    s.handle = VK_NULL_HANDLE;
  }

  descriptors.clear();
  samplers.clear();
}

void graphics_base::clear() {
  clear_render_graph();
  clear_resources();
  clear_descriptors();
}

void graphics_base::recreate_screensize_resources(const uint32_t, const uint32_t) {
  // какой алгоритм? в общем то все связи остаются какими есть
  // пробегаем все ресурсы у которых размер зависит, помечаем контейнеры
  // пересоздаем контейнеры и пересоздаем views

  vk::Device dev(device);
  vma::Allocator alc(allocator);

  std::vector<uint32_t> indices;
  indices.reserve(resource_containers.size());

  for (auto& res : resources) {
    if (res.role == role::present) {
      continue;
    }
    const auto& cv = DS_ASSERT_ARRAY_GET(constant_values, res.size);
    if (cv.type != value_type::screensize) {
      continue;
    }
    // Ресурс неактивного графа контейнера не получил (create_resources его пропустил), поэтому его handles
    // указывают в нулевой контейнер — то есть в чужой образ. Создавать по ним виды значит делать вид чужого
    // формата на чужой картинке; валидация это ловит, а без неё был бы тихий мусор. Пробел был латентным
    // ровно до первого конфига с ДВУМЯ графами.
    if (!is_resource_active(&res - resources.data())) {
      continue;
    }

    const bool is_image = role::is_image(res.role);

    const auto [size, exts] = res.compute_frame_size(this);
    const uint32_t buffering = res.compute_buffering(this);
    for (uint32_t i = 0; i < buffering; ++i) {
      if (is_image) {
        dev.destroy(res.handles[i].view);
        for (auto& level_view : res.handles[i].level_views) {
          dev.destroy(level_view);
          level_view = VK_NULL_HANDLE;
        }
      }

      const auto itr = std::find(indices.begin(), indices.end(), res.handles[i].index);
      if (itr == indices.end()) {
        indices.push_back(res.handles[i].index);
        // желательно слои прикрутить к контейнерам буферов
        // определять что картинка или нет по другим метрикам (например по мип уровням)
        auto& cont = DS_ASSERT_ARRAY_GET(resource_containers, res.handles[i].index);
        // Буфер по окну один в своём контейнере (см. create_resources): копии подряд с шагом,
        // выровненным под подвыделение.
        const size_t stride =
          is_image ? size : utils::align_to(size, buffer_suballocation_alignment(physical_device, res.usage_mask));
        cont.size = stride * buffering;
        cont.extent = exts;
        if (is_image) {
          cont.mips = res.compute_mip_levels(exts);
        }
      }
    }
  }

  for (uint32_t i = 0; i < indices.size(); ++i) {
    auto& cont = DS_ASSERT_ARRAY_GET(resource_containers, indices[i]);
    const uint32_t host_res = cont.host_access;

    if (cont.mem_ptr != nullptr) {
      alc.unmapMemory(cont.alloc);
      cont.mem_ptr = nullptr;
    }
    if (cont.is_image()) {
      alc.destroyImage(std::bit_cast<VkImage>(cont.handle), cont.alloc);
    } else {
      alc.destroyBuffer(std::bit_cast<VkBuffer>(cont.handle), cont.alloc);
    }

    cont.create_container(allocator, host_res);
  }

  for (auto& res : resources) {
    if (res.role == role::present) {
      continue;
    }
    const auto& cv = DS_ASSERT_ARRAY_GET(constant_values, res.size);
    if (cv.type != value_type::screensize) {
      continue;
    }
    if (!is_resource_active(&res - resources.data())) {
      continue; // см. выше: у неактивного ресурса нет своего контейнера
    }

    const bool is_image = role::is_image(res.role);

    const uint32_t buffering = res.compute_buffering(this);
    const auto [frame_size, frame_extent] = res.compute_frame_size(this);
    (void)frame_extent;
    for (uint32_t i = 0; i < buffering; ++i) {
      const auto& cont = DS_ASSERT_ARRAY_GET(resource_containers, res.handles[i].index);

      if (!is_image) {
        const size_t stride = utils::align_to(frame_size, buffer_suballocation_alignment(physical_device, res.usage_mask));
        res.handles[i].subbuffer.offset = stride * i;
        res.handles[i].subbuffer.size = frame_size;
        continue;
      }

      if (is_image) {
        const auto img_handle = std::bit_cast<VkImage>(cont.handle);
        const auto fmt = static_cast<vk::Format>(res.format_hint);

        // 'auto'-цепочка при новом размере окна может иметь ДРУГОЕ число уровней, поэтому оно пересчитывается,
        // а не берётся из старого subimage.
        const uint32_t levels = res.compute_mip_levels(cont.extent);
        auto range = std::bit_cast<vk::ImageSubresourceRange>(res.handles[i].subimage);
        range.baseMipLevel = 0;
        range.levelCount = levels;

        vk::ImageViewCreateInfo ivci{};
        ivci.image = img_handle;
        ivci.format = fmt;
        ivci.viewType = vk::ImageViewType::e2D;
        ivci.components = vk::ComponentMapping{};
        ivci.subresourceRange = range;

        res.handles[i].subimage = std::bit_cast<subresource_image>(range);
        if (!image_usage_needs_view(res.usage_mask)) {
          res.handles[i].view = VK_NULL_HANDLE;
          res.handles[i].level_views.fill(VK_NULL_HANDLE);
          continue;
        }
        res.handles[i].view = dev.createImageView(ivci);
        set_name(device, vk::ImageView(res.handles[i].view), res.name + ".view" + std::to_string(i));

        for (uint32_t level = 0; level < levels; ++level) {
          auto level_info = ivci;
          level_info.subresourceRange.baseMipLevel = level;
          level_info.subresourceRange.levelCount = 1;
          res.handles[i].level_views[level] = dev.createImageView(level_info);
          set_name(
            device, vk::ImageView(res.handles[i].level_views[level]),
            res.name + ".view" + std::to_string(i) + ".mip" + std::to_string(level));
        }
      }
    }
  }
}

void graphics_base::create_fences() {
  vk::Device dev(device);
  for (auto& f : fences) {
    dev.destroy(f);
  }
  fences.clear();
  fences.resize(frames_in_flight(), VK_NULL_HANDLE);
  for (uint32_t i = 0; i < fences.size(); ++i) {
    auto& f = fences[i];
    f = dev.createFence(vk::FenceCreateInfo(vk::FenceCreateFlagBits::eSignaled));
    set_name(device, vk::Fence(f), "frame_fence_" + std::to_string(i));
  }
}

void graphics_base::create_global_semaphores() {
  vk::Device dev(device);
  const uint32_t count = frames_in_flight();

  {
    uint32_t sem_index = find_semaphore("swapchain_image");
    if (sem_index == invalid_resource_slot) {
      sem_index = semaphores.size();
      semaphores.emplace_back().name = "swapchain_image";
    } else {
      auto& sem = DS_ASSERT_ARRAY_GET(semaphores, sem_index);
      for (auto& s : sem.handles) {
        dev.destroy(s);
        s = VK_NULL_HANDLE;
      }
    }

    auto& sem = DS_ASSERT_ARRAY_GET(semaphores, sem_index);
    for (uint32_t i = 0; i < count; ++i) {
      sem.handles[i] = dev.createSemaphore(vk::SemaphoreCreateInfo{});
    }

    swapchain_image_semaphore = sem_index;
  }

  {
    uint32_t sem_index = find_semaphore("finish_rendering");
    if (sem_index == invalid_resource_slot) {
      sem_index = semaphores.size();
      semaphores.emplace_back().name = "finish_rendering";
    } else {
      auto& sem = DS_ASSERT_ARRAY_GET(semaphores, sem_index);
      for (auto& s : sem.handles) {
        dev.destroy(s);
        s = VK_NULL_HANDLE;
      }
    }

    // finish_rendering — present-wait семафор: его держит vkQueuePresentKHR до показа образа,
    // поэтому он индексируется по ИНДЕКСУ ОБРАЗА свопчейна (см. submit_frame), а не по frame-in-flight.
    // Число образов на момент вызова ещё неизвестно (свопчейн создаётся позже), а движок и так
    // ограничивает образы max_frames_in_flight — поэтому создаём хэндлы на все слоты.
    auto& sem = DS_ASSERT_ARRAY_GET(semaphores, sem_index);
    for (uint32_t i = 0; i < max_frames_in_flight; ++i) {
      sem.handles[i] = dev.createSemaphore(vk::SemaphoreCreateInfo{});
    }

    finish_rendering_semaphore = sem_index;
  }
}

void graphics_base::draw() {
}

// ожидание фрейма лучше отдельно сделать
void graphics_base::prepare_frame() {
  update_frame();
  update_counters();
  update_conditional_passes();
  computed_current_frame_index = current_frame_in_flight();
  wait_fence();
  image_acquire();
  update_descriptors(); // тут перевыделения памяти, лучше убрать отсюда

  //if (!can_draw()) return;

  /*auto f = fences[computed_current_frame_index];
  const size_t sec1 = size_t(1000) * size_t(1000) * size_t(1000);
  const auto res = vk::Device(device).waitForFences(vk::Fence(f), true, sec1);
  if (res != vk::Result::eSuccess) utils::error{}("waitForFences failed for current frame {}", current_frame_index());
  vk::Device(device).resetFences(vk::Fence(f));*/

  // ???
}

void graphics_base::submit_frame() {
  if (!can_draw()) {
    return;
  }

  //const uint32_t frames_count = frames_in_flight();
  //const uint32_t cur_frame = current_frame_index();
  auto f = fences[computed_current_frame_index];

  // present-wait семафор индексируем по ИНДЕКСУ ОБРАЗА свопчейна (из acquireNextImage), а не по
  // frame-in-flight: его держит pending-present до показа образа, и он свободен ровно тогда, когда
  // этот образ снова заacquire'ен. Иначе пере-сигналим занятый презентом семафор (VU про "in use
  // by swapchain"). acquire-семафор остаётся per-frame — это другой семафор и к образу не привязан.
  const uint32_t current_index =
    (presentation_engine_type == presentation_engine_type::main)
      ? DS_ASSERT_ARRAY_GET(counters, swapchain_counter_index).get_value()
      : 0u;

  VkSemaphore finish_rendering = VK_NULL_HANDLE;
  if (presentation_engine_type == presentation_engine_type::main) {
    const auto& sem = DS_ASSERT_ARRAY_GET(semaphores, finish_rendering_semaphore);
    finish_rendering = sem.handles[current_index];
  }

  execution_graph.submit(this, graphics, finish_rendering, f);

  if (presentation_engine_type != presentation_engine_type::main) {
    return;
  }

  const auto handle = vk::Semaphore(finish_rendering);
  vk::SwapchainKHR sw(swapchain);

  vk::PresentInfoKHR pi{};
  pi.waitSemaphoreCount = 1;
  pi.pWaitSemaphores = &handle;
  pi.swapchainCount = 1;
  pi.pSwapchains = &sw;
  pi.pImageIndices = &current_index;
  const auto queue_lock = graphics.lock();
  const auto res = vk::Queue(graphics.handle()).presentKHR(pi);
  current_presentable_state = static_cast<uint32_t>(res);

  switch (res) {
    case vk::Result::eSuccess: [[fallthrough]];
    case vk::Result::eSuboptimalKHR: [[fallthrough]];
    case vk::Result::eErrorOutOfDateKHR: [[fallthrough]];
    case vk::Result::eErrorSurfaceLostKHR: break;
    default: utils::error{}("Could not acquire next swapchain image, got: {}", vk::to_string(res));
  }

  // Кэш считается записанным только после того, как кадр действительно отправлен: кадр, не дошедший до
  // submit, не должен закрывать поколение — иначе таблица осталась бы незапечённой навсегда.
  commit_conditional_passes();
}

void graphics_base::update_frame() {
  inc_counter(per_frame_counter_index);
}

void graphics_base::update_event() {
  update_constant_memory();
  inc_counter(per_update_counter_index);
}

bool graphics_base::can_draw() const {
  return presentable_state_stable() || presentable_state_suboptimal();
}

void graphics_base::inc_counter(const uint32_t slot) {
  auto& counter = DS_ASSERT_ARRAY_GET(counters, slot);

  // У условного счётчика частота сдвигов ограничена числом копий кэша: живых поколений не может быть больше,
  // чем копий, иначе кадр в полёте читает копию, которую уже перезаписали. Проверяем громко, а не молча:
  // ровно на таком молчании RND-33 дал историю, побитово равную текущему кадру, при правдоподобной картинке.
  if (slot < counter_min_advance_gap.size() && counter_min_advance_gap[slot] > 1) {
    const uint32_t now = per_frame_counter_index < counters.size()
                           ? DS_ASSERT_ARRAY_GET(counters, per_frame_counter_index).get_value()
                           : 0u;
    const uint32_t last = DS_ASSERT_ARRAY_GET(counter_last_advance, slot);
    const uint32_t gap = DS_ASSERT_ARRAY_GET(counter_min_advance_gap, slot);
    if (last != UINT32_MAX && now - last < gap) {
      utils::error{}(
        "Counter '{}' advanced {} frames after the previous advance, but its cache needs at least {}: "
        "увеличьте число копий ресурса кэша либо двигайте счётчик реже",
        counter.name, now - last, gap);
    }
    DS_ASSERT_ARRAY_GET(counter_last_advance, slot) = now;
  }

  counter.inc_next_value();
}

bool graphics_base::pass_executes_this_frame(const uint32_t pass_slot) const {
  if (pass_slot >= pass_executes.size()) {
    return true;
  }
  return DS_ASSERT_ARRAY_GET(pass_executes, pass_slot) != 0;
}

void graphics_base::update_conditional_passes() {
  if (pass_executes.size() != passes.size()) {
    pass_executes.assign(passes.size(), 1);
  }
  if (pass_observed_counter.size() != passes.size()) {
    pass_observed_counter.assign(passes.size(), UINT32_MAX);
  }

  for (uint32_t i = 0; i < passes.size(); ++i) {
    const auto& pass = DS_ASSERT_ARRAY_GET(passes, i);
    if (pass.counter == invalid_resource_slot) {
      pass_executes[i] = 1;
      continue;
    }
    // Сравнение по НЕравенству, а не '<': значение счётчика не обязано быть монотонным (swapchain-счётчик
    // выставляется номером образа из vkAcquireNextImageKHR), да и переполнение так перестаёт быть вопросом.
    const uint32_t value = DS_ASSERT_ARRAY_GET(counters, pass.counter).get_value();
    pass_executes[i] = uint8_t(DS_ASSERT_ARRAY_GET(pass_observed_counter, i) != value);
  }
}

void graphics_base::commit_conditional_passes() {
  for (uint32_t i = 0; i < passes.size() && i < pass_executes.size(); ++i) {
    const auto& pass = DS_ASSERT_ARRAY_GET(passes, i);
    if (pass.counter == invalid_resource_slot || pass_executes[i] == 0) {
      continue;
    }
    DS_ASSERT_ARRAY_GET(pass_observed_counter, i) = DS_ASSERT_ARRAY_GET(counters, pass.counter).get_value();
  }
}

void graphics_base::reset_pass_execution_state() {
  pass_observed_counter.assign(passes.size(), UINT32_MAX);
  pass_executes.assign(passes.size(), 1);
  counter_last_advance.assign(counters.size(), UINT32_MAX);
}

void graphics_base::update_counters() {
  for (auto& c : counters) {
    c.push_value();
  }
}

void graphics_base::image_acquire() {
  if (presentation_engine_type != presentation_engine_type::main) {
    return;
  }
  if (!can_draw()) {
    return;
  }

  if (surface == VK_NULL_HANDLE) {
    utils::error{}("No surface?");
  }

  const auto& sem = DS_ASSERT_ARRAY_GET(semaphores, swapchain_image_semaphore);
  const auto cur = sem.handles[computed_current_frame_index];
  //utils::info("Current image aqcuire semaphore {:p}", (const void*)cur);
  // прежний таймаут 1мс почти всегда падал в Timeout (vsync-кадр ~16мс). Берём щедрый, но конечный
  // (1с) — при норме acquire возвращается быстро, а при реальном дедлоке даст внятную ошибку, не hang.
  constexpr size_t acquire_timeout_ns = size_t(1000) * size_t(1000) * size_t(1000);
  const auto res = vk::Device(device).acquireNextImageKHR(swapchain, acquire_timeout_ns, cur);
  current_presentable_state = static_cast<uint32_t>(res.result);
  switch (res.result) {
    case vk::Result::eSuccess: [[fallthrough]];
    case vk::Result::eSuboptimalKHR: [[fallthrough]];
    case vk::Result::eErrorOutOfDateKHR: [[fallthrough]];
    case vk::Result::eErrorSurfaceLostKHR: break;
    default: utils::error{}("Could not acquire next swapchain image, got: {}", vk::to_string(res.result));
  }

  auto& counter = DS_ASSERT_ARRAY_GET(counters, swapchain_counter_index);
  counter.set_value(res.value);
  counter.push_value(); // ......
}

void graphics_base::update_constant_memory() {
  constants_memory[0] = constants_memory[1]; // копи
}

uint32_t graphics_base::compute_frame_index(const int32_t offset) const {
  return current_update_index() + offset;
}

uint32_t graphics_base::current_swapchain_image_index() const {
  const auto& c = DS_ASSERT_ARRAY_GET(counters, swapchain_counter_index);
  return c.get_value();
}

uint32_t graphics_base::current_frame_index() const {
  const auto& c = DS_ASSERT_ARRAY_GET(counters, per_frame_counter_index);
  return c.get_value();
}

uint32_t graphics_base::current_update_index() const {
  const auto& c = DS_ASSERT_ARRAY_GET(counters, per_update_counter_index);
  return c.get_value();
}

uint32_t graphics_base::frames_in_flight() const {
  if (frames_in_flight_constant_value_index == invalid_resource_slot) {
    return default_frames_in_flight;
  }
  const auto& c_value = DS_ASSERT_ARRAY_GET(constant_values, frames_in_flight_constant_value_index);
  return c_value.reduce_value();
}

uint32_t graphics_base::swapchain_frames() const {
  return swapchain_images.size();
}

uint32_t graphics_base::current_frame_in_flight() const {
  return current_frame_index() % frames_in_flight();
}

std::tuple<uint32_t, uint32_t> graphics_base::swapchain_extent() const {
  return swapchain_image_size;
}

uint32_t graphics_base::find_constant_value(const std::string_view& name) const {
  uint32_t i = 0;
  for (; i < constant_values.size() && constant_values[i].name != name; ++i) {
  }
  return i >= constant_values.size() ? invalid_resource_slot : i;
}

uint32_t graphics_base::find_resource(const std::string_view& name) const {
  uint32_t i = 0;
  for (; i < resources.size() && resources[i].name != name; ++i) {
  }
  return i >= resources.size() ? invalid_resource_slot : i;
}

uint32_t graphics_base::find_counter(const std::string_view& name) const {
  uint32_t i = 0;
  for (; i < counters.size() && counters[i].name != name; ++i) {
  }
  return i >= counters.size() ? invalid_resource_slot : i;
}

uint32_t graphics_base::find_constant(const std::string_view& name) const {
  uint32_t i = 0;
  for (; i < constants.size() && constants[i].name != name; ++i) {
  }
  return i >= constants.size() ? invalid_resource_slot : i;
}

uint32_t graphics_base::find_render_target(const std::string_view& name) const {
  uint32_t i = 0;
  for (; i < render_targets.size() && render_targets[i].name != name; ++i) {
  }
  return i >= render_targets.size() ? invalid_resource_slot : i;
}

uint32_t graphics_base::find_descriptor(const std::string_view& name) const {
  uint32_t i = 0;
  for (; i < descriptors.size() && descriptors[i].name != name; ++i) {
  }
  return i >= descriptors.size() ? invalid_resource_slot : i;
}

uint32_t graphics_base::find_sampler(const std::string_view& name) const {
  uint32_t i = 0;
  for (; i < samplers.size() && samplers[i].name != name; ++i) {
  }
  return i >= samplers.size() ? invalid_resource_slot : i;
}

uint32_t graphics_base::find_material(const std::string_view& name) const {
  uint32_t i = 0;
  for (; i < materials.size() && materials[i].name != name; ++i) {
  }
  return i >= materials.size() ? invalid_resource_slot : i;
}

uint32_t graphics_base::find_geometry(const std::string_view& name) const {
  uint32_t i = 0;
  for (; i < geometries.size() && geometries[i].name != name; ++i) {
  }
  return i >= geometries.size() ? invalid_resource_slot : i;
}

//uint32_t painter_base::find_geometry_instance(const std::string_view& name) const {
//  uint32_t i = 0;
//  for (; i < geometry_instances.size() && geometry_instances[i].name != name; ++i) {}
//  return i >= geometry_instances.size() ? invalid_resource_slot : i;
//}

uint32_t graphics_base::find_draw_group(const std::string_view& name) const {
  uint32_t i = 0;
  for (; i < draw_groups.size() && draw_groups[i].name != name; ++i) {
  }
  return i >= draw_groups.size() ? invalid_resource_slot : i;
}

uint32_t graphics_base::find_execution_step(const std::string_view& name) const {
  uint32_t i = 0;
  for (; i < steps.size() && steps[i].name != name; ++i) {
  }
  return i >= steps.size() ? invalid_resource_slot : i;
}

uint32_t graphics_base::find_execution_pass(const std::string_view& name) const {
  uint32_t i = 0;
  for (; i < passes.size() && passes[i].name != name; ++i) {
  }
  return i >= passes.size() ? invalid_resource_slot : i;
}

uint32_t graphics_base::find_render_graph(const std::string_view& name) const {
  uint32_t i = 0;
  for (; i < graphs.size() && graphs[i].name != name; ++i) {
  }
  return i >= graphs.size() ? invalid_resource_slot : i;
}

uint32_t graphics_base::find_semaphore(const std::string_view& name) const {
  uint32_t i = 0;
  for (; i < semaphores.size() && semaphores[i].name != name; ++i) {
  }
  return i >= semaphores.size() ? invalid_resource_slot : i;
}

uint32_t graphics_base::register_pair(const uint32_t draw_group, const uint32_t mesh, const uint32_t max_count) {
  auto& group = DS_ASSERT_ARRAY_GET(draw_groups, draw_group);

  const uint32_t check = find_pair(draw_group, mesh);
  if (check != invalid_resource_slot) {
    utils::error{}("Draw group '{}' already has pair with mesh {}", group.name, mesh);
  }

  uint32_t index = pairs.size();
  mesh_draw_group_pair* cur_pair = nullptr;
  const auto itr = std::find_if(pairs.begin(), pairs.end(), [](const auto& pair) {
    return pair.draw_group == invalid_resource_slot && pair.mesh == invalid_resource_slot;
  });
  if (itr != pairs.end()) {
    cur_pair = &(*itr);
    index = std::distance(pairs.begin(), itr);
  } else {
    pairs.emplace_back();
    cur_pair = &pairs.back();
  }

  cur_pair->draw_group_name = group.name;

  cur_pair->draw_group = draw_group;
  cur_pair->mesh = mesh;
  cur_pair->max_size = max_count;

  if (group.pairs.empty()) {
    cur_pair->instance_offset = 0;
    cur_pair->indirect_offset = 0;
  } else {
    const uint32_t last_pair_index = group.pairs.back();
    const auto& last_pair = DS_ASSERT_ARRAY_GET(pairs, last_pair_index);
    cur_pair->instance_offset = last_pair.instance_offset + last_pair.max_size * group.stride;
    // У пары ОДНА indirect-команда (шаги рисуют drawIndirect(..., 1, 32)). Прежде смещение росло на
    // max_size команд предыдущей пары: вторая пара группы уезжала за `draw_capacity` команд буфера.
    cur_pair->indirect_offset = last_pair.indirect_offset + uint32_t(indirect_buffer_size);
  }

  const auto& budget_cv = DS_ASSERT_ARRAY_GET(constant_values, group.budget_constant);
  const size_t val = budget_cv.reduce_value();
  // val — максимальное число инстансов группы.
  if (val * group.stride < cur_pair->instance_offset + cur_pair->max_size * group.stride) {
    utils::error{}("Could not allocate {} instances for draw group '{}' and mesh {}, maximum budget < offset + max pair size ({} < {})", cur_pair->max_size, group.name, mesh, (val * group.stride), (cur_pair->instance_offset + cur_pair->max_size * group.stride));
  }
  const auto& capacity_cv = DS_ASSERT_ARRAY_GET(constant_values, group.types_constant);
  const size_t draw_capacity = capacity_cv.reduce_value();
  if (group.pairs.size() + 1 > draw_capacity) {
    utils::error{}("Could not register pair {} for draw group '{}' and mesh {}: draw_capacity {} is the number of pairs the group holds", group.pairs.size() + 1, group.name, mesh, draw_capacity);
  }

  group.pairs.push_back(index);
  return index;
}

// constant::offset задан в БАЙТАХ (см. commit_parsed_resources), а память констант — массив uint32_t,
// поэтому смещение обязано делиться на размер элемента. Без деления вторая и последующие константы читались
// и писались вчетверо дальше своего места: первая константа с offset 0 работала, поэтому ошибка жила
// незамеченной до первого конфига с двумя константами.
void* graphics_base::get_constant_data(const uint32_t index) {
  const auto& constant = DS_ASSERT_ARRAY_GET(constants, index);
  return reinterpret_cast<void*>(constants_memory[0].data() + constant.offset / sizeof(uint32_t));
}

const void* graphics_base::get_constant_data(const uint32_t index) const {
  const auto& constant = DS_ASSERT_ARRAY_GET(constants, index);
  return reinterpret_cast<const void*>(constants_memory[0].data() + constant.offset / sizeof(uint32_t));
}

void graphics_base::write_constant_data(const uint32_t slot, const void* data, const size_t size) {
  const auto& constant = DS_ASSERT_ARRAY_GET(constants, slot);
  if (constant.size < size) {
    utils::error{}("Trying to copy object more size than constant '{}'", constant.name);
  }
  auto ptr = reinterpret_cast<void*>(constants_memory[1].data() + constant.offset / sizeof(uint32_t));
  memcpy(ptr, data, size);
}

void graphics_base::unregister_pair(const uint32_t draw_group, const uint32_t mesh) {
  const uint32_t pair_index = find_pair(draw_group, mesh);
  if (pair_index == invalid_resource_slot) {
    return;
  }

  auto& group = DS_ASSERT_ARRAY_GET(draw_groups, draw_group);
  const auto itr = std::find(group.pairs.begin(), group.pairs.end(), pair_index);
  group.pairs.erase(itr);

  pairs[pair_index].draw_group_name.clear();
  pairs[pair_index].draw_group = invalid_resource_slot;
  pairs[pair_index].mesh = invalid_resource_slot;
}

void graphics_base::unregister_mesh(const uint32_t mesh) {
  for (uint32_t draw_group = 0; draw_group < draw_groups.size(); ++draw_group) {
    unregister_pair(draw_group, mesh);
  }
}

uint32_t graphics_base::find_pair(const uint32_t draw_group, const uint32_t mesh) const {
  for (uint32_t i = 0; i < pairs.size(); ++i) {
    if (pairs[i].draw_group == draw_group && pairs[i].mesh == mesh) {
      return i;
    }
  }

  return invalid_resource_slot;
}

int32_t graphics_base::commit_parsed_resources(render_config_storage& storage) {
  // если дошли до этой точки то все связи уже в порядке (парсинг сделан снаружи, п.7)

  std::vector<std::string> draw_group_names(draw_groups.size());
  for (uint32_t i = 0; i < draw_groups.size(); ++i) {
    draw_group_names[i] = draw_groups[i].name;
  }

  // Меняются только объекты, используемые submitted-кадрами этого graphics_base. Present здесь
  // не трогаем, поэтому достаточно его frame fences; queue waitIdle остаётся WSI-lifecycle мерой
  // при пересоздании/уничтожении swapchain на уровне simul::render_runtime.
  wait_all_fences();

  // уничтожим старое (в т.ч. resource_containers — их в storage нет, это рантайм GPU)
  clear_prev_resources();

  // забираем распарсенный конфиг из storage
  std::swap(constant_values, storage.constant_values);
  std::swap(counters, storage.counters);
  std::swap(resources, storage.resources);
  std::swap(constants, storage.constants);
  std::swap(render_targets, storage.render_targets);
  std::swap(descriptors, storage.descriptors);
  std::swap(samplers, storage.samplers);
  std::swap(materials, storage.materials);
  std::swap(geometries, storage.geometries);
  std::swap(draw_groups, storage.draw_groups);
  std::swap(steps, storage.steps);
  std::swap(passes, storage.passes);
  std::swap(graphs, storage.graphs);

  swapchain_counter_index = storage.swapchain_counter_index;
  per_frame_counter_index = storage.per_frame_counter_index;
  per_update_counter_index = storage.per_update_counter_index;
  swapchain_slot = storage.swapchain_slot;

  DE_LOG(catalogue::log_domain::render, flow,
         "graphics_base: parsed resources={}, graphs={}, swapchain_slot={}",
         resources.size(),
         graphs.size(),
         swapchain_slot);

  size_t offset = 0;
  for (auto& c : constants) {
    c.offset = offset;
    offset += c.size;
  }

  constants_memory[0].clear();
  constants_memory[1].clear();

  constants_memory[0].resize(offset / sizeof(uint32_t), 0);
  constants_memory[1].resize(offset / sizeof(uint32_t), 0);

  // Фаза 3: если заданы resident-графы — считаем объединённый used-set и создаём ТОЛЬКО
  // их ресурсы/дескрипторы. Иначе graph_filtered_ остаётся false ⇒ создаём всё.
  graph_filtered_ = false;
  if (!resident_graphs_.empty()) {
    std::vector<uint32_t> graph_indices;
    graph_indices.reserve(resident_graphs_.size());
    for (const auto& graph_name : resident_graphs_) {
      const uint32_t gi = find_render_graph(graph_name);
      if (gi == invalid_resource_slot) {
        utils::warn("graphics_base: resident graph '{}' was not found, skipping", graph_name);
        continue;
      }
      graph_indices.push_back(gi);
    }

    if (!graph_indices.empty()) {
      compute_active_masks(graph_indices);
    } else {
      utils::warn("graphics_base: no resident graphs found; creating all resources");
    }
  }

  // начинаем создавать все подряд
  create_samplers(); // до layout'ов: immutable-сэмплеры зашиваются в descriptor set layout
  create_descriptor_set_layouts();
  create_resources();
  initialize_temporal_resources(); // история на старте должна быть пустой и в правильном layout, а не мусором
  recreate_descriptor_pool(); // размеры пула — по фактическим дескрипторам (texture_count уже клампнут)
  create_descriptor_sets();
  revalidate_pairs(draw_group_names);
  update_descriptors();
  create_fences();
  create_global_semaphores();

  // теперь кажется все

  return 0;
}

void graphics_base::recreate_swapchain(const uint32_t width, const uint32_t height) {
  if (presentation_engine_type != presentation_engine_type::main) {
    return;
  }

  if (surface == VK_NULL_HANDLE) {
    utils::error{}("Could not recreate swapchain: no surface");
  }

  if (swapchain_slot == invalid_resource_slot) {
    utils::error{}(
      "Could not recreate swapchain: resource with role 'present' was not created, resources={}, graphs={}",
      resources.size(),
      graphs.size());
  }
  auto& res = DS_ASSERT_ARRAY_GET(resources, swapchain_slot);

  vk::Device dev(device);
  vk::PhysicalDevice pd(physical_device);
  const auto presents = pd.getSurfacePresentModesKHR(surface);
  const auto formats = pd.getSurfaceFormatsKHR(surface);
  const auto caps = pd.getSurfaceCapabilitiesKHR(surface);

  const auto present_mode = choose_swapchain_present_mode(
    presents, vk::PresentModeKHR(desirable_present_mode), vk::PresentModeKHR(fallback_present_mode));
  const auto format = choose_swapchain_surface_format(formats);
  const auto extent = choose_swapchain_extent(width, height, caps);

  for (uint32_t i = 0; i < swapchain_images.size(); ++i) {
    dev.destroy(res.handles[i].view);
  }

  swapchain_images.clear();

  // sanity check
  assert(extent.width != 0 && extent.height != 0);
  this->swapchain_image_size = std::make_tuple(extent.width, extent.height);

  vk::SwapchainCreateInfoKHR sci{};
  sci.surface = surface;
  sci.minImageCount = frames_in_flight();
  sci.imageFormat = format.format;
  sci.imageColorSpace = format.colorSpace;
  sci.imageExtent = extent;
  sci.imageArrayLayers = 1;
  sci.imageUsage = static_cast<vk::ImageUsageFlags>(res.usage_mask);
  sci.presentMode = present_mode;
  sci.oldSwapchain = swapchain;

  auto new_swapchain = vk::Device(device).createSwapchainKHR(sci);
  if (swapchain != VK_NULL_HANDLE) {
    vk::Device(device).destroy(swapchain);
    swapchain = VK_NULL_HANDLE;
  }

  swapchain = new_swapchain;

  set_name(device, vk::SwapchainKHR(swapchain), "graphics_base.swapchain");

  const auto vk_images = dev.getSwapchainImagesKHR(swapchain);
  swapchain_images.resize(vk_images.size(), VK_NULL_HANDLE);
  static_assert(sizeof(VkImage) == sizeof(vk::Image));
  memcpy(swapchain_images.data(), vk_images.data(), sizeof(vk_images[0]) * vk_images.size());

  // Present-only свопчейн (его лишь блитят в конце) имеет usage = TRANSFER_DST и вида не получает.
  const bool needs_view = image_usage_needs_view(res.usage_mask);

  vk::ImageSubresourceRange range{};
  range.aspectMask = vk::ImageAspectFlagBits::eColor;
  range.baseMipLevel = 0;
  range.levelCount = 1;
  range.baseArrayLayer = 0;
  range.layerCount = 1;

  for (uint32_t i = 0; i < swapchain_images.size(); ++i) {
    res.handles[i].index = invalid_resource_slot;
    res.handles[i].subimage = std::bit_cast<subresource_image>(range);

    set_name(device, vk::Image(swapchain_images[i]), res.name + ".image" + std::to_string(i));

    if (!needs_view) {
      res.handles[i].view = VK_NULL_HANDLE;
      continue;
    }

    vk::ImageViewCreateInfo ivci{};
    ivci.image = swapchain_images[i];
    ivci.format = format.format;
    ivci.viewType = vk::ImageViewType::e2D;
    ivci.components = vk::ComponentMapping{};
    ivci.subresourceRange = range;
    res.handles[i].view = dev.createImageView(ivci);

    set_name(device, vk::ImageView(res.handles[i].view), res.name + ".view" + std::to_string(i));
  }
}

void graphics_base::clear_prev_resources() {
  vk::Device dev(device);
  vma::Allocator a(allocator);
  dev.resetDescriptorPool(descriptor_pool);
  dev.resetCommandPool(command_pool);

  clear();

  constant_values.clear();
  counters.clear();
  resource_containers.clear();
  resources.clear();
  constants.clear();
  render_targets.clear();
  descriptors.clear();
  materials.clear();
  geometries.clear();
  draw_groups.clear();
  steps.clear();
  passes.clear();
  graphs.clear();

  constants_memory[0].clear();
  constants_memory[1].clear();

  // пары не трогаем пока что
}

void graphics_base::create_samplers() {
  for (auto& s : samplers) {
    sampler_maker sm{vk::Device(device)};
    sm.filter(vk::Filter(s.min_filter), vk::Filter(s.mag_filter));
    sm.mipmapMode(vk::SamplerMipmapMode(s.mipmap_mode));
    // Без явного диапазона LOD maxLod остаётся нулём, и любая выборка уровня выше нулевого МОЛЧА возвращает
    // нулевой — мип-цепочка выглядела бы созданной и нерабочей одновременно. Верхняя граница снята: сколько
    // уровней есть у вида, столько и доступно.
    sm.lod(0.0f, VK_LOD_CLAMP_NONE, 0.0f);
    sm.addressMode(vk::SamplerAddressMode(s.address_u), vk::SamplerAddressMode(s.address_v), vk::SamplerAddressMode(s.address_w));
    if (s.compare_enable != 0) {
      sm.compareOp(VK_TRUE, vk::CompareOp(s.compare_op));
    }
    s.handle = sm.create(s.name);
    DE_LOG(catalogue::log_domain::render, flow, "graphics_base: created sampler '{}'", s.name);
  }
}

void graphics_base::create_descriptor_set_layouts() {
  for (uint32_t di = 0; di < descriptors.size(); ++di) {
    if (!is_descriptor_active(di)) {
      continue; // Фаза 3: дескриптор не нужен resident-графам
    }
    auto& desc = descriptors[di];
    descriptor_set_layout_maker dslm(device);
    // combined() хранит pImmutableSamplers = samplers.data(); держим эти векторы живыми до create()
    std::vector<std::vector<vk::Sampler>> imm_keep;
    imm_keep.reserve(desc.layout.size() + 1);
    for (uint32_t i = 0; i < desc.layout.size(); ++i) {
      const auto& bind = desc.layout[i];
      const auto& res = DS_ASSERT_ARRAY_GET(resources, bind.resource);
      // Размер массива binding'а — это не число копий ресурса: шейдеру показывается либо текущая копия
      // (одиночный дескриптор), либо окно истории из history копий. Копии, существующие только против гонок
      // кадров в полёте, шейдеру не видны, поэтому размер массива задан конфигом и не зависит от
      // frames_in_flight (см. descriptor::binding).
      const uint32_t array_size = bind.array_size();
      // history == 0 => одиночный дескриптор текущей копии; history == N => окно из N копий истории
      const auto stage = vk::ShaderStageFlags(bind.stages);
      if (bind.sampler != invalid_resource_slot) {
        // sampled + sampler => combinedImageSampler с immutable-сэмплером (по одному на элемент массива)
        imm_keep.emplace_back(array_size, vk::Sampler(samplers[bind.sampler].handle));
        dslm.combined(i, vk::DescriptorType::eCombinedImageSampler, stage, imm_keep.back());
      } else {
        dslm.binding(i, convertdt(bind.usage, role::is_image(res.role)), stage, array_size);
      }
    }
    // asset-текстуры РАЗДЕЛЕНЫ (bindless v2): binding L = SAMPLED_IMAGE массив (пишется рендером),
    // binding L+1 = SAMPLER массив (immutable пул; шейдер берёт по sampler_id из id).
    if (desc.texture_count > 0) {
      // Кламп размера массива sampled-image по лимиту устройства (пишем обратно — его читает биндер).
      const auto& lim = vk::PhysicalDevice(physical_device).getProperties().limits;
      const uint32_t cap = std::min(lim.maxPerStageDescriptorSampledImages, lim.maxDescriptorSetSampledImages);
      if (desc.texture_count > cap) {
        utils::warn("descriptor '{}': texture_count {} > device cap {} — clamped", desc.name, desc.texture_count, cap);
        desc.texture_count = cap;
      }
      const uint32_t img_binding = uint32_t(desc.layout.size());
      const auto tex_stage = vk::ShaderStageFlags(desc.texture_stage);
      dslm.binding(img_binding, vk::DescriptorType::eSampledImage, tex_stage, desc.texture_count);

      // sampler-пул: immutable-семплеры на binding L+1 (через combined с типом eSampler — pImmutableSamplers)
      if (!desc.texture_samplers.empty()) {
        std::vector<vk::Sampler> pool;
        pool.reserve(desc.texture_samplers.size());
        for (const uint32_t si : desc.texture_samplers) {
          pool.push_back(vk::Sampler(samplers[si].handle));
        }
        imm_keep.push_back(std::move(pool));
        dslm.combined(img_binding + 1, vk::DescriptorType::eSampler, tex_stage, imm_keep.back());
      }
    }
    desc.setlayout = dslm.create(desc.name);
  }
}

// Фаза 3: транзитивный used-set resident-графов → resource_active_mask_/descriptor_active_mask_.
// Над-аппроксимация БЕЗОПАСНА (лишний активный ресурс = как раньше; пропущенный нужный = краш),
// поэтому берём с запасом. pass.read|write уже агрегирует барьеры шагов, ресурсы local-дескриптора,
// cmd-ресурсы и subpass/pass-барьеры (см. parse_execution_step2/parse_execution_pass2). Отдельно
// доносим то, что read/write НЕ покрывает: буферы draw_group и ресурсы дескрипторов из step.sets.
void graphics_base::compute_active_masks(const std::vector<uint32_t>& graph_indices) {
  // Маски — bitset<maximum_rendering_resources_count>; больше 256 графов/ресурсов/дескрипторов сейчас
  // неразумно — падаем громко (позже придумаем динамику).
  if (graphs.size() > maximum_rendering_resources_count) {
    utils::error{}("graphics_base: graphs={} exceed mask capacity {}", graphs.size(), maximum_rendering_resources_count);
  }
  if (resources.size() > maximum_rendering_resources_count) {
    utils::error{}("graphics_base: resources={} exceed mask capacity {}", resources.size(), maximum_rendering_resources_count);
  }
  if (descriptors.size() > maximum_rendering_resources_count) {
    utils::error{}("graphics_base: descriptors={} exceed mask capacity {}", descriptors.size(), maximum_rendering_resources_count);
  }

  graph_active_mask_.reset();
  resource_active_mask_.reset();
  descriptor_active_mask_.reset();
  graph_filtered_ = true;

  const auto mark_res = [&](const uint32_t idx) {
    if (idx != invalid_resource_slot && idx < resources.size()) {
      resource_active_mask_.set(idx);
    }
  };
  const auto mark_desc = [&](const uint32_t idx) {
    if (idx != invalid_resource_slot && idx < descriptors.size()) {
      descriptor_active_mask_.set(idx);
    }
  };

  for (const uint32_t graph_index : graph_indices) {
    if (graph_index >= graphs.size()) {
      continue;
    }
    graph_active_mask_.set(graph_index);

    const auto& graph = DS_ASSERT_ARRAY_GET(graphs, graph_index);
    mark_res(graph.present_source);

    for (const uint32_t pass_index : graph.passes) {
      const auto& pass = DS_ASSERT_ARRAY_GET(passes, pass_index);

      // pass-level барьеры и subpass-вложения (все слоты; read/write НЕ покрывает transfer_dst/upload и т.п.)
      for (const auto& group : pass.barriers) {
        for (const auto& info : group) {
          mark_res(info.slot);
        }
      }
      for (const auto& group : pass.subpasses) {
        for (const auto& info : group) {
          mark_res(info.slot);
        }
      }

      if (pass.render_target != invalid_resource_slot) {
        const auto& rt = DS_ASSERT_ARRAY_GET(render_targets, pass.render_target);
        for (const auto& [res_idx, usage] : rt.resources) {
          mark_res(res_idx);
        }
      }

      for (const uint32_t step_index : pass.steps) {
        if (step_index == UINT32_MAX) {
          continue; // маркер next_subpass
        }
        const auto& step = DS_ASSERT_ARRAY_GET(steps, step_index);

        // step.barriers уже вбирает barriers + step.resources (local-descr) + cmd_params.resources
        // (см. parse_execution_step2), но берём ещё и cmd_params явно — над-аппроксимация безопасна.
        for (const auto& target : step.barriers) {
          mark_res(target.resource);
        }
        for (const auto& [res_idx, usage] : step.cmd_params.resources) {
          mark_res(res_idx);
        }

        mark_desc(step.descriptor);
        for (const uint32_t d : step.sets) {
          mark_desc(d);
        }

        if (step.draw_group != invalid_resource_slot) {
          const auto& dg = DS_ASSERT_ARRAY_GET(draw_groups, step.draw_group);
          mark_res(dg.instances_buffer);
          mark_res(dg.indirect_buffer);
          mark_desc(dg.descriptor);
        }
      }
    }
  }

  // used-дескрипторы → их layout-ресурсы (ресурсы из sets, не попавшие в pass.read/write)
  for (uint32_t d = 0; d < descriptors.size(); ++d) {
    if (!descriptor_active_mask_[d]) {
      continue;
    }
    for (const auto& bind : descriptors[d].layout) {
      mark_res(bind.resource);
    }
  }

  DE_LOG(catalogue::log_domain::render, flow,
         "graphics_base: {} resident graph(s) use {}/{} resources, {}/{} descriptors",
         graph_active_mask_.count(), resource_active_mask_.count(), resources.size(), descriptor_active_mask_.count(), descriptors.size());
}

void graphics_base::create_resources() {
  // Собираем Vulkan usage только по resident-графам, если включена фильтрация. Когда два графа
  // живут одновременно, общий ресурс получает union usage обоих графов и не требует пересоздания
  // при переключении между ними.
  std::vector<vk::BufferUsageFlags> buffer_flags(resources.size());
  std::vector<vk::ImageUsageFlags> image_flags(resources.size());

  const auto add_usage = [&](const uint32_t res_index, const usage::values usage) {
    const auto& res = DS_ASSERT_ARRAY_GET(resources, res_index);
    const bool is_image = role::is_image(res.role);
    if (is_image) {
      image_flags[res_index] = image_flags[res_index] | convertiuf(usage);
    } else {
      buffer_flags[res_index] = buffer_flags[res_index] | convertbuf(usage);
    }
  };

  const auto consume_step = [&](const step_base& step) {
    for (const auto& target : step.barriers) {
      add_usage(target.resource, target.usage);
    }
  };

  const auto consume_pass = [&](const execution_pass_base& pass) {
    for (const auto& subpass : pass.barriers) {
      for (const auto& info : subpass) {
        add_usage(info.slot, info.usage);
      }
    }

    for (const auto& subpass : pass.subpasses) {
      for (const auto& info : subpass) {
        add_usage(info.slot, info.usage);
      }
    }
  };

  if (graph_filtered_) {
    for (uint32_t gi = 0; gi < graphs.size(); ++gi) {
      if (!is_graph_active(gi)) {
        continue;
      }
      const auto& graph = graphs[gi];
      for (const uint32_t pass_index : graph.passes) {
        const auto& pass = DS_ASSERT_ARRAY_GET(passes, pass_index);
        for (const uint32_t step_index : pass.steps) {
          if (step_index == UINT32_MAX) {
            continue;
          }
          consume_step(DS_ASSERT_ARRAY_GET(steps, step_index));
        }
        consume_pass(pass);
      }
    }
  } else {
    for (const auto& step : steps) {
      consume_step(step);
    }
    for (const auto& pass : passes) {
      consume_pass(pass);
    }
  }

  for (uint32_t di = 0; di < descriptors.size(); ++di) {
    if (!is_descriptor_active(di)) {
      continue;
    }
    for (const auto& bind : descriptors[di].layout) {
      add_usage(bind.resource, bind.usage);
    }
  }

  //const auto& caps = vk::PhysicalDevice(physical_device).getSurfaceCapabilitiesKHR(surface);
  //const auto& ext = choose_swapchain_extent(caps.currentExtent.width, caps.currentExtent.height, caps);
  vma::Allocator al(allocator);

  // имя?
  struct matching_resources {
    struct extent extent;
    uint32_t format;
    uint32_t usage_mask;
    uint32_t mips;
    uint32_t samples;
    bool is_buffer;
    bool screensize; // буфер по размеру окна живёт в своём контейнере (пересоздание по окну)
    uint32_t host_access; // host_access_*

    uint32_t layers;
    uint32_t layer_offset;

    size_t offset;
    size_t size;

    size_t layer_size;

    std::string name;
  };

  std::vector<matching_resources> matching;

  std::vector<uint32_t> container_table(resources.size(), 0);
  std::vector<size_t> frame_sizes(resources.size(), 0);
  std::vector<size_t> frame_strides(resources.size(), 0);

  for (uint32_t i = 0; i < resources.size(); ++i) {
    auto& res = resources[i];

    const bool is_image = role::is_image(res.role);

    // Копии temporal-ресурса чистятся при создании (initialize_temporal_resources), иначе первый кадр читал
    // бы историю из мусора. Значит движок сам требует у ресурса transfer_dst — граф про эту запись не знает.
    if (res.history_depth > 0) {
      if (is_image) {
        image_flags[i] = image_flags[i] | vk::ImageUsageFlagBits::eTransferDst;
      } else {
        buffer_flags[i] = buffer_flags[i] | vk::BufferUsageFlagBits::eTransferDst;
      }
    }

    if (is_image) {
      res.usage_mask = res.usage_mask | static_cast<uint32_t>(image_flags[i]);
    } else {
      res.usage_mask = res.usage_mask | static_cast<uint32_t>(buffer_flags[i]);
    }

    if (res.role == role::present) {
      continue;
    }
    if (!is_resource_active(i)) {
      continue; // Фаза 3: ресурс не нужен активному графу — не создаём контейнер
    }

    const bool is_buffer = role::is_buffer(res.role);
    //const auto& size_value = DS_ASSERT_ARRAY_GET(constant_values, res.size);

    uint32_t res_mips = 1;
    // Буфер чтения хостом (readback) — в кэшируемой памяти, остальные видимые хосту — для записи.
    const uint32_t host_access = !role::is_host_visible(res.role) ? host_access_none
                               : (is_buffer && role::is_readback(res.role)) ? host_access_read
                                                                            : host_access_write;

    // тут бы мы хотели еще как то сгруппировать ресурсы
    // наверное придется ввести маленькую предварительную структуру

    // размеры буферов так то должны быть aligned к 16
    // и размеры картинок тоже поди нужно алигнуть к чему то

    auto [buffer_size, image_extent] = res.compute_frame_size(this);
    const uint32_t buffering = res.compute_buffering(this);
    const bool screensize_buffer =
      is_buffer && DS_ASSERT_ARRAY_GET(constant_values, res.size).type == value_type::screensize;
    if (role::is_image(res.role)) {
      // Число уровней считается от размера уровня 0, поэтому 'auto' при resize честно пересчитывается
      res_mips = res.compute_mip_levels(image_extent);
    }
    const size_t frame_size = buffer_size;
    const size_t frame_stride = is_buffer
                                  ? utils::align_to(frame_size, buffer_suballocation_alignment(physical_device, res.usage_mask))
                                  : frame_size;
    frame_sizes[i] = frame_size;
    frame_strides[i] = frame_stride;

    if (buffering == 0) {
      utils::error{}("Invalid buffering for resource '{}'", res.name);
    }

    if (buffering > max_frames_in_flight) {
      utils::error{}(
        "Resource '{}' needs {} copies (период '{}' + {} кадров истории), а хранилище рассчитано на {}: "
        "уменьшите глубину истории либо число кадров в полёте",
        res.name, buffering, type::to_string(res.type), res.history_depth, max_frames_in_flight);
    }

    // если у нас роль present то мы пропускаем этот ресурс и создадим его отдельно при создании свопчеина

    //auto image_extent = ext;
    //size_t buffer_size = 0;

    //if (size_value.type == value_type::screensize) {
    //  const auto& [xs, ys, zs] = size_value.current_scale;
    //  buffer_size = size_t(ext.width * xs) * size_t(ext.height * ys) * size_t(res.size_hint);
    //  image_extent = vk::Extent2D(ext.width * xs, ext.height * ys);
    //} else if (size_value.type == value_type::fixed) {
    //  const auto& [x, y, z] = size_value.current_value;
    //  const auto& [xs, ys, zs] = size_value.current_scale;
    //  buffer_size = size_t(x*xs) * size_t(res.size_hint);
    //  image_extent = vk::Extent2D(x * xs, x * xs);
    //} else if (size_value.type == value_type::fixed_2d) {
    //  const auto& [x, y, z] = size_value.current_value;
    //  const auto& [xs, ys, zs] = size_value.current_scale;
    //  buffer_size = size_t(x * xs) * size_t(y*ys) * size_t(res.size_hint);
    //  image_extent = vk::Extent2D(x * xs, y * ys);
    //} else if (size_value.type == value_type::fixed_3d) {
    //  const auto& [x, y, z] = size_value.current_value;
    //  const auto& [xs, ys, zs] = size_value.current_scale;
    //  buffer_size = size_t(x*xs) * size_t(y*ys) * size_t(z*zs) * size_t(res.size_hint);
    //  image_extent = vk::Extent2D(x * xs, y * ys);

    //  if (!is_buffer) utils::error{}("Not implemented");
    //}
    //
    //// наверное указать что за глобальная юниформа? а сколько их бывает то
    //if (res.role == role::global_uniform) {
    //  // константа (данные камеры)
    //  buffer_size = res.size_hint; // ???
    //} else if (res.role == role::frame_constants) {
    //  // константа (счетчик фреймов + время + ???)
    //  buffer_size = res.size_hint; // ???
    //} else if (res.role == role::indirect) {
    //  // размер одного буфера фиксирован
    //  buffer_size = sizeof(vk::DrawIndirectCommand) * 2;
    //}

    // Копии картинки лежат СЛОЯМИ одного образа, а у трёхмерного образа Vulkan слои запрещает. Поэтому у
    // объёмного ресурса каждая копия получает свой образ: контейнеры создаются подряд, по одному на копию, и
    // ни с кем не делятся. Из-за этого объёмный ресурс стоит дороже дескрипторами и аллокациями — это цена
    // третьей оси, а не недоделка.
    const bool is_volume_image = !is_buffer && image_extent.is_volume();
    if (is_volume_image) {
      container_table[i] = uint32_t(matching.size());
      for (uint32_t copy = 0; copy < buffering; ++copy) {
        auto& entry = matching.emplace_back();
        entry.extent = image_extent;
        entry.format = res.format_hint;
        entry.usage_mask = res.usage_mask;
        entry.mips = res_mips;
        entry.samples = res.samples;
        entry.is_buffer = false;
        entry.host_access = host_access;
        entry.layers = 1;
        entry.layer_offset = 0;
        entry.offset = 0;
        entry.size = frame_stride;
        entry.layer_size = frame_stride;
        entry.name = res.name + ".copy" + std::to_string(copy);
      }
      continue;
    }

    auto itr = std::find_if(matching.begin(), matching.end(), [&](const auto& data) -> bool {
      if (data.extent.is_volume()) {
        return false; // объёмный контейнер принадлежит одной копии одного ресурса
      }
      if (is_buffer != data.is_buffer) {
        return false;
      }
      if (host_access != data.host_access) {
        return false;
      }

      if (is_buffer && data.is_buffer) {
        // Буфер по размеру окна пересоздаётся вместе с окном и раскладку копий пересчитывает только
        // для себя: делить контейнер с соседями он не может.
        if (screensize_buffer || data.screensize) {
          return false;
        }
        return res.usage_mask == data.usage_mask;
      }

      const bool size_match = image_extent.x == data.extent.x && image_extent.y == data.extent.y &&
                              image_extent.z == data.extent.z;
      const bool format_match = res.format_hint == data.format;
      const bool usage_mask_match = res.usage_mask == data.usage_mask;
      const bool mips_match = res_mips == data.mips;
      const bool samples_match = res.samples == data.samples;
      return size_match && format_match && usage_mask_match && mips_match && samples_match;
    });

    if (itr == matching.end()) {
      matching.emplace_back();
      matching.back().extent = image_extent;
      matching.back().format = res.format_hint;
      matching.back().usage_mask = res.usage_mask;
      matching.back().mips = res_mips;
      matching.back().samples = res.samples;
      matching.back().is_buffer = is_buffer;
      matching.back().screensize = screensize_buffer;
      matching.back().host_access = host_access;
      matching.back().layers = 0;
      matching.back().layer_offset = 0;
      matching.back().offset = 0;
      matching.back().size = 0;
      matching.back().layer_size = frame_stride;

      itr = matching.begin() + (matching.size() - 1);
    }

    // буферизация присутствует для всех, но по слоям она только у картинок
    // на хосте никаких layers наверное не будет и нужно несколько ресурсов городить
    // не будет, да надо в принципе отказаться от host visible картинок в этом контексте
    if (!is_buffer) {
      itr->layers += buffering;
    }
    itr->size += frame_stride * buffering;
    if (itr->name.empty()) {
      itr->name = res.name;
    } else {
      itr->name += " | " + res.name;
    }

    container_table[i] = std::distance(matching.begin(), itr);
  }

  for (auto& data : matching) {
    auto& cont = resource_containers.emplace_back();
    cont.name = std::move(data.name);
    cont.format = data.format;
    cont.layers = data.layers;
    cont.mips = data.mips;
    cont.samples = data.samples;
    cont.usage_mask = data.usage_mask;
    cont.extent = data.extent;
    cont.size = data.size;
    cont.mem_ptr = nullptr;

    cont.create_container(allocator, data.host_access);
  }

  // вот мы создали контейнеры, теперь заполним сами ресурсы
  vk::Device dev(device);

  for (uint32_t i = 0; i < resources.size(); ++i) {
    auto& res = resources[i];

    if (res.role == role::present) {
      continue; // swapchain создаётся отдельно в recreate_swapchain()
    }
    if (!is_resource_active(i)) {
      continue; // Фаза 3: пропускаем неактивные
    }

    const uint32_t first_cont_index = container_table[i];

    const bool is_image = role::is_image(res.role);
    const bool is_volume_image = is_image && resource_containers[first_cont_index].extent.is_volume();

    const uint32_t buffering = res.compute_buffering(this);
    const auto frame_size = frame_sizes[i];
    const auto frame_stride = frame_strides[i];

    for (uint32_t j = 0; j < buffering; ++j) {
      // У объёмного ресурса контейнеры лежат подряд, по одному на копию; у остальных копии это слои одного
      const uint32_t cont_index = is_volume_image ? first_cont_index + j : first_cont_index;
      auto& match = matching[cont_index];
      auto& cont = resource_containers[cont_index];

      res.handles[j].index = cont_index;
      if (is_image) {
        const auto img_handle = std::bit_cast<VkImage>(cont.handle);

        const auto fmt = static_cast<vk::Format>(res.format_hint);
        vk::ImageAspectFlags aspect = vk::ImageAspectFlagBits::eColor;
        if (fmt == vk::Format::eD16Unorm) {
          aspect = vk::ImageAspectFlagBits::eDepth;
        }
        if (fmt == vk::Format::eD32Sfloat) {
          aspect = vk::ImageAspectFlagBits::eDepth;
        }
        if (fmt == vk::Format::eD16UnormS8Uint) {
          aspect = vk::ImageAspectFlagBits::eDepth | vk::ImageAspectFlagBits::eStencil;
        }
        if (fmt == vk::Format::eD24UnormS8Uint) {
          aspect = vk::ImageAspectFlagBits::eDepth | vk::ImageAspectFlagBits::eStencil;
        }
        if (fmt == vk::Format::eD32SfloatS8Uint) {
          aspect = vk::ImageAspectFlagBits::eDepth | vk::ImageAspectFlagBits::eStencil;
        }

        const uint32_t levels = match.mips;

        const bool volume = cont.extent.is_volume();

        vk::ImageViewCreateInfo ivci{};
        ivci.image = img_handle;
        ivci.format = fmt;
        // Тип вида следует типу образа: объёмный образ даёт sampler3D/image3D, и слой у него ровно один.
        ivci.viewType = volume ? vk::ImageViewType::e3D : vk::ImageViewType::e2D;
        ivci.components = vk::ComponentMapping{};
        ivci.subresourceRange = vk::ImageSubresourceRange{};
        // определяется форматом? ролью?
        ivci.subresourceRange.aspectMask = aspect;
        ivci.subresourceRange.baseMipLevel = 0;
        ivci.subresourceRange.levelCount = levels;
        ivci.subresourceRange.baseArrayLayer = volume ? 0 : match.layer_offset + j;
        ivci.subresourceRange.layerCount = 1;

        res.handles[j].subimage = std::bit_cast<subresource_image>(ivci.subresourceRange);
        if (!image_usage_needs_view(res.usage_mask)) {
          res.handles[j].view = VK_NULL_HANDLE;
          res.handles[j].level_views.fill(VK_NULL_HANDLE);
          continue;
        }

        // Вид на всю цепочку: только он годится для выборки с LOD
        res.handles[j].view = dev.createImageView(ivci);
        set_name(device, vk::ImageView(res.handles[j].view), res.name + ".view" + std::to_string(j));

        // Виды на отдельные уровни: storage-картинка и attachment адресуют РОВНО один уровень (у
        // imageLoad/imageStore нет LOD), поэтому цепочке нужен ещё и вид на каждый уровень отдельно.
        for (uint32_t level = 0; level < levels; ++level) {
          auto level_info = ivci;
          level_info.subresourceRange.baseMipLevel = level;
          level_info.subresourceRange.levelCount = 1;
          res.handles[j].level_views[level] = dev.createImageView(level_info);
          set_name(
            device, vk::ImageView(res.handles[j].level_views[level]),
            res.name + ".view" + std::to_string(j) + ".mip" + std::to_string(level));
        }
      } else {
        res.handles[j].subbuffer.offset = match.offset + frame_stride * j;
        res.handles[j].subbuffer.size = frame_size;
      }
    }

    if (!is_volume_image) {
      auto& match = matching[first_cont_index];
      match.offset += frame_stride * buffering;
      match.layer_offset += buffering;
    }
  }
}

void graphics_base::initialize_temporal_resources(const bool screensize_only) {
  std::vector<uint32_t> temporal_slots;
  for (uint32_t i = 0; i < resources.size(); ++i) {
    const auto& res = resources[i];
    if (res.history_depth == 0 || !is_resource_active(i) || res.role == role::present) {
      continue;
    }
    if (screensize_only) {
      const auto& size_value = DS_ASSERT_ARRAY_GET(constant_values, res.size);
      if (size_value.type != value_type::screensize) {
        continue;
      }
    }
    if (res.history_usage == usage::values::count) {
      utils::error{}("Resource '{}' has history depth {} but no history usage resolved", res.name, res.history_depth);
    }
    temporal_slots.push_back(i);
  }

  if (temporal_slots.empty()) {
    return;
  }

  vk::Device dev(device);
  vk::CommandBufferAllocateInfo cbai{};
  cbai.commandPool = command_pool;
  cbai.level = vk::CommandBufferLevel::ePrimary;
  cbai.commandBufferCount = 1;
  const auto buffers = dev.allocateCommandBuffers(cbai);
  vk::CommandBuffer task(buffers[0]);
  task.begin(vk::CommandBufferBeginInfo(vk::CommandBufferUsageFlagBits::eOneTimeSubmit));

  for (const uint32_t slot : temporal_slots) {
    const auto& res = resources[slot];
    const uint32_t buffering = res.compute_buffering(this);
    const auto history_usage = static_cast<usage::values>(res.history_usage);

    for (uint32_t j = 0; j < buffering; ++j) {
      const auto& handle = res.handles[j];
      const auto& cont = DS_ASSERT_ARRAY_GET(resource_containers, handle.index);

      if (!role::is_image(res.role)) {
        task.fillBuffer(std::bit_cast<VkBuffer>(cont.handle), handle.subbuffer.offset, handle.subbuffer.size, 0u);
        continue;
      }

      const auto image = std::bit_cast<VkImage>(cont.handle);
      const auto range = std::bit_cast<vk::ImageSubresourceRange>(handle.subimage);

      vk::ImageMemoryBarrier to_clear{};
      to_clear.srcAccessMask = vk::AccessFlags{};
      to_clear.dstAccessMask = vk::AccessFlagBits::eTransferWrite;
      to_clear.oldLayout = vk::ImageLayout::eUndefined;
      to_clear.newLayout = vk::ImageLayout::eTransferDstOptimal;
      to_clear.image = image;
      to_clear.subresourceRange = range;
      task.pipelineBarrier(
        vk::PipelineStageFlagBits::eTopOfPipe, vk::PipelineStageFlagBits::eTransfer,
        vk::DependencyFlags{}, nullptr, nullptr, to_clear);

      const bool is_depth = (range.aspectMask & vk::ImageAspectFlagBits::eDepth) == vk::ImageAspectFlagBits::eDepth;
      if (is_depth) {
        task.clearDepthStencilImage(image, vk::ImageLayout::eTransferDstOptimal, vk::ClearDepthStencilValue(0.0f, 0), range);
      } else {
        task.clearColorImage(image, vk::ImageLayout::eTransferDstOptimal, vk::ClearColorValue(std::array<float, 4>{0.0f, 0.0f, 0.0f, 0.0f}), range);
      }

      vk::ImageMemoryBarrier to_history{};
      to_history.srcAccessMask = vk::AccessFlagBits::eTransferWrite;
      to_history.dstAccessMask = convertam(history_usage);
      to_history.oldLayout = vk::ImageLayout::eTransferDstOptimal;
      to_history.newLayout = convertil(history_usage);
      to_history.image = image;
      to_history.subresourceRange = range;
      task.pipelineBarrier(
        vk::PipelineStageFlagBits::eTransfer, convertps(history_usage),
        vk::DependencyFlags{}, nullptr, nullptr, to_history);
    }
  }

  task.end();

  const auto fence = dev.createFence(vk::FenceCreateInfo{});
  {
    vk::SubmitInfo si{};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &task;
    const auto queue_lock = graphics.lock();
    const auto res = vk::Queue(graphics.handle()).submit(1, &si, fence);
    if (res != vk::Result::eSuccess) {
      utils::error{}("Could not submit temporal resource initialization: {}", vk::to_string(res));
    }
  }

  const size_t sec1 = size_t(1000) * size_t(1000) * size_t(1000);
  if (dev.waitForFences(fence, true, sec1) != vk::Result::eSuccess) {
    utils::error{}("Temporal resource initialization did not finish in time");
  }
  dev.destroy(fence);
  dev.freeCommandBuffers(command_pool, task);

  DE_LOG(catalogue::log_domain::render, flow, "temporal resources initialized: {} resources cleared to empty history", temporal_slots.size());
}

void graphics_base::recreate_descriptor_pool() {
  // Считаем нужды по типам: на каждый АКТИВНЫЙ дескриптор — per-set число дескрипторов каждого типа
  // (resource-bindings по буферизации ресурса + asset-текстурный массив texture_count),
  // умноженное на число кадровых копий сета (frames_in_flight). Линейная аккумуляция по типам —
  // их немного, map не нужен.
  const uint32_t frames = frames_in_flight();
  std::vector<std::pair<vk::DescriptorType, uint32_t>> counts;
  const auto add = [&](const vk::DescriptorType t, const uint32_t c) {
    for (auto& [tt, cc] : counts) {
      if (tt == t) {
        cc += c;
        return;
      }
    }
    counts.emplace_back(t, c);
  };

  uint32_t sets_total = 0;
  for (uint32_t di = 0; di < descriptors.size(); ++di) {
    if (!is_descriptor_active(di)) {
      continue;
    }
    const auto& d = descriptors[di];
    for (const auto& bind : d.layout) {
      if (bind.sampler != invalid_resource_slot) {
        add(vk::DescriptorType::eCombinedImageSampler, bind.array_size());
      } else {
        add(convertdt(bind.usage, role::is_image(resources[bind.resource].role)), bind.array_size());
      }
    }
    if (d.texture_count > 0) {
      add(vk::DescriptorType::eSampledImage, d.texture_count); // массив картинок (пишется)
      if (!d.texture_samplers.empty()) {
        add(vk::DescriptorType::eSampler, uint32_t(d.texture_samplers.size())); // immutable пул
      }
    }
    sets_total += frames;
  }

  std::vector<vk::DescriptorPoolSize> sizes;
  sizes.reserve(counts.size());
  for (const auto& [t, c] : counts) {
    if (c > 0) {
      sizes.emplace_back(t, c * frames);
    }
  }
  if (sizes.empty()) {
    sizes.emplace_back(vk::DescriptorType::eUniformBuffer, 1); // пустой пул создавать нельзя
  }

  vk::Device dev(device);
  if (descriptor_pool != VK_NULL_HANDLE) {
    dev.destroy(descriptor_pool);
    descriptor_pool = VK_NULL_HANDLE;
  }

  vk::DescriptorPoolCreateInfo dpci{};
  dpci.maxSets = std::max(256u, sets_total);
  dpci.poolSizeCount = uint32_t(sizes.size());
  dpci.pPoolSizes = sizes.data();
  descriptor_pool = dev.createDescriptorPool(dpci);
  set_name(device, vk::DescriptorPool(descriptor_pool), "graphics_base.descriptor_pool");
}

void graphics_base::create_descriptor_sets() {
  for (uint32_t di = 0; di < descriptors.size(); ++di) {
    if (!is_descriptor_active(di)) {
      continue; // Фаза 3: дескриптор не нужен активному графу
    }
    auto& d = descriptors[di];
    descriptor_set_maker dsm(device);
    for (uint32_t i = 0; i < frames_in_flight(); ++i) {
      dsm.layout(d.setlayout);
    }

    const auto arr = dsm.create(descriptor_pool, d.name + ".set");
    memcpy(d.sets.data(), arr.data(), arr.size() * sizeof(arr[0]));
  }
}

void graphics_base::revalidate_pairs(const std::vector<std::string>& prev_drav_group_names) {
  for (auto& pair : pairs) {
    const auto& old_name = prev_drav_group_names[pair.draw_group];
    const uint32_t index = check(find_draw_group(old_name), "draw_group", old_name, "revalidate_pairs");
    pair.draw_group = index;
  }
}

// предположим эта функция только про заполнить дескрипторы хоть чем то
void graphics_base::update_descriptors() {
  std::vector<vk::WriteDescriptorSet> writes;
  std::vector<std::tuple<size_t, bool>> offsets;
  std::vector<vk::DescriptorBufferInfo> buffers;
  std::vector<vk::DescriptorImageInfo> images;

  const uint32_t cur_frame_index = current_frame_index();
  const uint32_t frames_in_flight_count = frames_in_flight();
  const uint32_t current_set_index = cur_frame_index % frames_in_flight_count;

  for (uint32_t i = 0; i < descriptors.size(); ++i) {
    if (!is_descriptor_active(i)) {
      continue; // Фаза 3: пропускаем дескрипторы вне активного графа
    }
    const auto& d = descriptors[i];
    const auto set = d.sets[current_set_index];

    for (uint32_t bind = 0; bind < d.layout.size(); ++bind) {
      const auto& layout_bind = d.layout[bind];
      const auto& res = resources[layout_bind.resource];
      const uint32_t buffering = res.compute_buffering(this);
      // Без history — один дескриптор на текущую копию; с history = N — окно из N зафиксированных копий
      // ([0] прошлый кадр … [N-1] N кадров назад). Копии, существующие только против гонок кадров в
      // полёте, шейдеру не показываются.
      const uint32_t array_size = layout_bind.array_size();
      // frames_back(j): без history — текущая копия, с history — j+1 кадров назад
      const bool is_image = role::is_image(res.role);
      const bool combined = layout_bind.sampler != invalid_resource_slot;

      writes.emplace_back();
      writes.back().dstSet = set;
      writes.back().dstBinding = bind;
      writes.back().dstArrayElement = 0;
      writes.back().descriptorCount = array_size;
      writes.back().descriptorType = combined ? vk::DescriptorType::eCombinedImageSampler : convertdt(layout_bind.usage, is_image);

      if (is_image) {
        offsets.push_back(std::make_tuple(images.size(), is_image));
        for (uint32_t j = 0; j < array_size; ++j) {
          const auto& counter = DS_ASSERT_ARRAY_GET(counters, res.swap);
          const uint32_t current_clock = counter.get_value();
          // Порядок ФИКСИРОВАННЫЙ и осмысленный: [0] — текущая копия, [1] — предыдущий кадр, [2] —
          // позапрошлый. Поэтому шейдер берёт историю по константному индексу и ему не нужно передавать
          // номер кадра.
          const uint32_t final_index = history_copy_index(current_clock, layout_bind.frames_back(j), buffering);

          images.emplace_back();
          // immutable-сэмплер уже в layout; для combined достаточно view (sampler в write игнорируется)
          images.back().sampler = combined ? vk::Sampler(samplers[layout_bind.sampler].handle) : vk::Sampler(nullptr);
          // Биндинг с уровнем получает вид НА УРОВЕНЬ, без уровня — вид на всю цепочку. Для картинки без мипов
          // это одно и то же по содержимому, поэтому обычный случай ничего не замечает.
          images.back().imageView = layout_bind.mip == invalid_resource_slot
                                      ? res.handles[final_index].view
                                      : res.handles[final_index].level_views[layout_bind.mip];
          if (images.back().imageView == VK_NULL_HANDLE) {
            utils::error{}(
              "Descriptor '{}' binding {} asks mip {} of resource '{}', which has no such level",
              d.name, bind, layout_bind.mip, res.name);
          }
          images.back().imageLayout = convertil(layout_bind.usage);
        }
      } else {
        offsets.push_back(std::make_tuple(buffers.size(), is_image));
        for (uint32_t j = 0; j < array_size; ++j) {
          const uint32_t current_clock = counters[res.swap].value;
          const uint32_t final_index = history_copy_index(current_clock, layout_bind.frames_back(j), buffering);

          const auto& cont = resource_containers[res.handles[final_index].index];
          auto handle = std::bit_cast<VkBuffer>(cont.handle);

          buffers.emplace_back();
          buffers.back().buffer = handle;
          const auto& sub = res.handles[final_index].subbuffer;
          const size_t available = sub.offset < cont.size ? cont.size - sub.offset : 0;
          buffers.back().offset = sub.offset;
          buffers.back().range = sub.size <= available ? sub.size : available;
        }
      }
    }
  }

  for (size_t i = 0; i < writes.size(); ++i) {
    const auto& [offset, is_image] = offsets[i];
    if (is_image) {
      writes[i].pImageInfo = &images[offset];
    } else {
      writes[i].pBufferInfo = &buffers[offset];
    }
  }

  vk::Device dev(device);
  dev.updateDescriptorSets(writes, nullptr);
}

void graphics_base::wait_fence() {
  if (!can_draw()) {
    return;
  }

  auto f = fences[computed_current_frame_index];
  const size_t sec1 = size_t(1000) * size_t(1000) * size_t(1000);
  const auto res = vk::Device(device).waitForFences(vk::Fence(f), true, sec1);
  if (res != vk::Result::eSuccess) {
    utils::error{}("waitForFences failed for current frame {}", current_frame_index());
  }
  vk::Device(device).resetFences(vk::Fence(f));
}

// Позиция пасса в графе, который сигналит эту семафору (invalid_resource_slot — никто).
static uint32_t find_signal_position(const graphics_base* base, const render_graph_base& graph, const std::string_view& name) {
  for (uint32_t i = 0; i < graph.passes.size(); ++i) {
    const auto& pass = DS_ASSERT_ARRAY_GET(base->passes, graph.passes[i]);
    for (const auto& signal_name : pass.signal) {
      if (signal_name == name) {
        return i;
      }
    }
  }
  return invalid_resource_slot;
}

// Ожидание семафора ПРЕДЫДУЩЕГО кадра. Такие ожидания складываются в конец списка и считаются отдельно:
// на первом submit'е инстанса их никто ещё не сигналил, и submit отрезает хвост.
static void add_previous_frame_wait(
  const render_graph_instance& out, execution_group& group, const uint32_t local_sem_index, const vk::PipelineStageFlags stages) {
  const auto& sem = DS_ASSERT_ARRAY_GET(out.local_semaphores, local_sem_index);
  for (uint32_t j = 0; j < group.frames.size(); ++j) {
    const uint32_t prev = j == 0 ? uint32_t(group.frames.size()) - 1 : j - 1;
    group.frames[j].wait_for.push_back(sem.handles[prev]);
    group.frames[j].wait_for_stages.push_back(static_cast<uint32_t>(stages));
    group.frames[j].cross_frame_waits += 1;
  }
}

static vk::PipelineStageFlags pass_wait_stages(const execution_pass_base& pass) {
  vk::PipelineStageFlags stages{};
  if (pass.has_step_type(step_type::graphics)) {
    stages = stages | vk::PipelineStageFlagBits::eAllGraphics;
  }
  if (pass.has_step_type(step_type::compute)) {
    stages = stages | vk::PipelineStageFlagBits::eComputeShader;
  }
  if (pass.has_step_type(step_type::transfer)) {
    stages = stages | vk::PipelineStageFlagBits::eTransfer;
  }
  static_assert(step_type::count == 3);
  return stages;
}

// Читает ли пасс этот ресурс КАК ИСТОРИЮ, то есть есть ли у него биндинг с history > 0. Именно это
// объявление (а не факт чтения ресурса вообще) и есть источник кросс-кадровой зависимости: обычное чтение
// текущей копии никакого порядка между кадрами не требует.
static bool pass_reads_history(const graphics_base* base, const execution_pass_base& pass, const uint32_t res_index) {
  for (const uint32_t step_index : pass.steps) {
    if (step_index == invalid_resource_slot) {
      continue;
    }
    const auto& step = DS_ASSERT_ARRAY_GET(base->steps, step_index);
    for (const uint32_t set_index : step.sets) {
      const auto& d = DS_ASSERT_ARRAY_GET(base->descriptors, set_index);
      for (const auto& bind : d.layout) {
        if (bind.resource == res_index && bind.history > 0) {
          return true;
        }
      }
    }
  }
  return false;
}

// Вывод кросс-кадрового порядка из объявленного чтения истории. Ни семафоры, ни ожидания в конфиге для
// этого писать не надо: 'history = N' у биндинга говорит, что пасс читает копию, записанную N кадров назад,
// а значит должен дождаться пасса-писателя предыдущего кадра. Ручной wait_previous остаётся escape hatch
// для случаев, которые из дескрипторов не видны.
static void derive_history_ordering(const graphics_base* base, render_graph_instance& out, const render_graph_base& graph) {
  // Семафора создаётся на ПАРУ (писатель, читатель), а не на писателя. Бинарный семафор — это один сигнал на
  // одно ожидание: если два разных пасса читают историю одного ресурса и ждут одну семафору, второе ожидание
  // повиснет на неотсигналенном примитиве. Поэтому писатель сигналит по одной семафоре на каждого читателя.
  std::vector<std::tuple<uint32_t, uint32_t, uint32_t>> pair_semaphores;

  for (uint32_t res_index = 0; res_index < base->resources.size(); ++res_index) {
    const auto& res = DS_ASSERT_ARRAY_GET(base->resources, res_index);
    if (res.history_depth == 0) {
      continue;
    }

    std::vector<uint32_t> readers;
    std::vector<uint32_t> writers;
    for (uint32_t i = 0; i < graph.passes.size(); ++i) {
      const auto& pass = DS_ASSERT_ARRAY_GET(base->passes, graph.passes[i]);
      if (pass.write.test(res_index)) {
        writers.push_back(i);
      }
      if (pass_reads_history(base, pass, res_index)) {
        readers.push_back(i);
      }
    }

    if (readers.empty()) {
      continue; // историю просил другой граф
    }

    // Ресурс на условном счётчике упорядочен не семафором, а ГОРИЗОНТОМ ФЕНСА: у такого счётчика разрыв между
    // сдвигами не меньше frames_in_flight (см. validate_conditional_passes), поэтому прошлое поколение записано
    // кадром, чей фенс текущий кадр уже дождался. Семафор здесь не только лишний, но и неверный: он указывал бы
    // на пасс ПРЕДЫДУЩЕГО кадра, а писало поколение совсем другое, более раннее.
    bool conditional = false;
    for (const auto pass_index : graph.passes) {
      if (DS_ASSERT_ARRAY_GET(base->passes, pass_index).counter == res.swap) {
        conditional = true;
        break;
      }
    }
    if (conditional) {
      DE_LOG(catalogue::log_domain::render, flow,
             "graph '{}': history of cached resource '{}' is ordered by the fence horizon, not by a semaphore",
             graph.name, res.name);
      continue;
    }

    if (writers.empty()) {
      // Историю может производить не только пасс, но и ХОСТ: он пишет копию текущего кадра, пока GPU читает
      // предыдущую, и это разные копии по самой арифметике период+история. Кросс-кадровый порядок тут не
      // нужен — на GPU в такой ресурс никто не пишет, а запись хоста упорядочена отправкой прошлого кадра.
      if (role::is_host_visible(res.role)) {
        DE_LOG(catalogue::log_domain::render, flow,
               "graph '{}': history of host-written resource '{}' needs no pass ordering", graph.name, res.name);
        continue;
      }

      utils::error{}(
        "Graph '{}' reads resource '{}' as history, but neither a pass of this graph nor the host writes it: "
        "истории просто не появится — читать будет нечего",
        graph.name, res.name);
    }

    for (const uint32_t w : writers) {
      const auto& writer_pass = DS_ASSERT_ARRAY_GET(base->passes, graph.passes[w]);

      for (const uint32_t r : readers) {
        const auto existing = std::find_if(pair_semaphores.begin(), pair_semaphores.end(), [&](const auto& entry) {
          return std::get<0>(entry) == w && std::get<1>(entry) == r;
        });
        if (existing != pair_semaphores.end()) {
          continue; // этот порядок уже выведен по другому history-ресурсу
        }

        const auto& reader_pass = DS_ASSERT_ARRAY_GET(base->passes, graph.passes[r]);
        const uint32_t sem_index = out.create_semaphore(
          "history:" + writer_pass.name + "->" + reader_pass.name, base->frames_in_flight());
        const auto& sem = DS_ASSERT_ARRAY_GET(out.local_semaphores, sem_index);

        auto& writer_group = DS_ASSERT_ARRAY_GET(out.groups, w);
        for (uint32_t j = 0; j < writer_group.frames.size(); ++j) {
          writer_group.frames[j].signal.push_back(sem.handles[j]);
        }

        auto& reader_group = DS_ASSERT_ARRAY_GET(out.groups, r);
        add_previous_frame_wait(out, reader_group, sem_index, pass_wait_stages(reader_pass));
        pair_semaphores.emplace_back(w, r, sem_index);

        DE_LOG(catalogue::log_domain::render, flow,
               "graph '{}': pass '{}' waits previous frame of pass '{}' (history of '{}')",
               graph.name, reader_pass.name, writer_pass.name, res.name);
      }
    }
  }
}

// Проверки условных пассов. Всё, что тут ловится, иначе проявилось бы молчаливой неверной картинкой, а не
// сбоем: кэш, записанный не в ту копию, выглядит как «просто другой кадр».
void graphics_base::validate_conditional_passes(const uint32_t graph_index) {
  const auto& graph = DS_ASSERT_ARRAY_GET(graphs, graph_index);
  counter_min_advance_gap.assign(counters.size(), 1);
  counter_last_advance.assign(counters.size(), UINT32_MAX);

  const uint32_t frames = frames_in_flight();

  for (const auto pass_index : graph.passes) {
    const auto& pass = DS_ASSERT_ARRAY_GET(passes, pass_index);
    if (pass.counter == invalid_resource_slot) {
      continue;
    }

    uint32_t written = 0;
    for (uint32_t res_index = 0; res_index < resources.size(); ++res_index) {
      if (!pass.write.test(res_index)) {
        continue;
      }
      const auto& res = DS_ASSERT_ARRAY_GET(resources, res_index);

      // Свопчейн условным быть не может: образ надо заполнять каждый кадр, иначе на экран уедет чужой кадр.
      if (res.role == role::present) {
        utils::error{}(
          "Pass '{}' is bound to counter '{}' but writes presentable resource '{}': "
          "пасс, трогающий свопчейн, обязан исполняться каждый кадр",
          pass.name, DS_ASSERT_ARRAY_GET(counters, pass.counter).name, res.name);
      }

      // Ресурс кэша обязан жить на ТОМ ЖЕ счётчике: индекс копии выводится из значения счётчика, поэтому
      // сдвиг сам даёт новый слот, а кадры без сдвига читают тот же. На чужом счётчике один сдвиг обновил бы
      // одну копию из нескольких, а остальные кадры читали бы пустоту.
      if (res.swap != pass.counter) {
        utils::error{}(
          "Pass '{}' is bound to counter '{}' but writes resource '{}' living on counter '{}': "
          "ресурс кэша обязан вращаться тем же счётчиком, что и гейт пасса",
          pass.name, DS_ASSERT_ARRAY_GET(counters, pass.counter).name, res.name,
          DS_ASSERT_ARRAY_GET(counters, res.swap).name);
      }

      // Разрыв считается от ПЕРИОДА, а не от полного числа копий: копии истории заняты прошлыми поколениями и
      // свободными для записи не являются, поэтому история не имеет права ослаблять ограничение.
      const uint32_t period = type::compute_buffering(this, res.type);
      if (period < 2) {
        utils::error{}(
          "Cache resource '{}' has period {}: в момент перезаписи кадры в полёте ещё читают старое содержимое, "
          "поэтому минимум — две копии",
          res.name, period);
      }

      // Живых поколений не больше, чем копий периода: в окне из frames_in_flight-1 предыдущих кадров может
      // быть не больше period-1 сдвигов. Отсюда минимальный разрыв между сдвигами, и он ВЫВОДИТСЯ.
      const uint32_t window = frames > 1 ? frames - 1 : 1;
      uint32_t gap = (window + period - 2) / (period - 1);

      // А если кэш ещё и читается как история, разрыв поднимается до frames_in_flight. Это и есть цена за
      // историю ПОКОЛЕНИЙ: прошлое поколение тогда записано за горизонтом фенса кадра, его запись
      // гарантированно завершена, и выводить кросс-кадровый семафор не нужно (его и невозможно вывести —
      // писало поколение не обязательно предыдущим кадром).
      if (res.history_depth > 0) {
        gap = std::max(gap, frames);
      }
      auto& stored = DS_ASSERT_ARRAY_GET(counter_min_advance_gap, pass.counter);
      stored = std::max(stored, gap);
      written += 1;
    }

    if (written == 0) {
      utils::error{}(
        "Pass '{}' is bound to counter '{}' but writes nothing: гейт по счётчику имеет смысл только у пасса, "
        "который что-то кэширует",
        pass.name, DS_ASSERT_ARRAY_GET(counters, pass.counter).name);
    }
  }

}

render_graph_instance graphics_base::create_render_graph_instance(const uint32_t index) {
  if (index >= graphs.size()) {
    utils::error{}("Try to get graph with index {}, but array has {} graphs", index, graphs.size());
  }

  const auto& graph = DS_ASSERT_ARRAY_GET(graphs, index);

  render_graph_instance out;
  out.type = step_interface::type::render_graph;
  out.super = index;
  out.device = device;

  for (const auto pass_index : graph.passes) {
    const auto& pass = DS_ASSERT_ARRAY_GET(passes, pass_index);

    auto ptr = std::make_unique<execution_pass_instance>();
    ptr->type = step_interface::type::execution_pass;
    ptr->super = pass_index;
    ptr->device = device;

    // создаем рендер пасс и фреймбуферы
    ptr->create_related_primitives(this);

    auto ptr_raw = ptr.get();

    out.groups.emplace_back();
    auto& group = out.groups.back();
    group.device = device;
    group.pool = command_pool;
    group.pass_slot = pass_index;
    group.steps.push_back(ptr_raw);
    group.frames.resize(frames_in_flight());
    group.populate_command_buffers();

    out.steps.emplace_back(std::move(ptr));
    out.viewport_steps.push_back(ptr_raw);

    uint32_t subpass_index = 0;
    for (const auto step_index : pass.steps) {
      // next_subpass ???
      if (step_index == UINT32_MAX) {
        // тут мы создадим специальную штуку которая барьеры подхватит

        auto ptr = std::make_unique<subpass_next>();
        ptr->type = step_interface::type::step;
        ptr->super = pass_index;
        ptr->renderpass = ptr_raw->renderpass;
        ptr->index = subpass_index;

        auto ptr_raw = ptr.get();
        group.steps.push_back(ptr_raw);
        out.steps.emplace_back(std::move(ptr));

        subpass_index += 1;
        continue;
      }

      const auto& step = DS_ASSERT_ARRAY_GET(steps, step_index);

      step_interface* cur_step = nullptr;
      switch (step.cmd_params.type) {
        case command::values::draw: cur_step = create_render_step<graphics_draw>(out, step_index, device, ptr_raw->renderpass, subpass_index, pass.render_target); break;
        case command::values::draw_indexed: cur_step = create_render_step<graphics_draw_indexed>(out, step_index, device, ptr_raw->renderpass, subpass_index, pass.render_target); break;
        case command::values::draw_indirect: cur_step = create_render_step<graphics_draw_indirect>(out, step_index, device, ptr_raw->renderpass, subpass_index, pass.render_target); break;
        case command::values::draw_indexed_indirect: cur_step = create_render_step<graphics_draw_indexed_indirect>(out, step_index, device, ptr_raw->renderpass, subpass_index, pass.render_target); break;
        case command::values::draw_constant: cur_step = create_render_step<graphics_draw_constant>(out, step_index, device, ptr_raw->renderpass, subpass_index, pass.render_target); break;
        case command::values::draw_indexed_constant: cur_step = create_render_step<graphics_draw_indexed_constant>(out, step_index, device, ptr_raw->renderpass, subpass_index, pass.render_target); break;
        case command::values::draw_ui: cur_step = create_render_step<graphics_draw_ui>(out, step_index, device, ptr_raw->renderpass, subpass_index, pass.render_target); break;
        case command::values::draw_regions: cur_step = create_render_step<graphics_draw_regions>(out, step_index, device, ptr_raw->renderpass, subpass_index, pass.render_target); break;
        case command::values::dispatch_indirect: cur_step = create_render_step<compute_dispatch_indirect>(out, step_index, device); break;
        case command::values::dispatch_constant: cur_step = create_render_step<compute_dispatch_constant>(out, step_index, device); break;
        case command::values::copy_buffer: cur_step = create_render_step<transfer_copy_buffer>(out, step_index); break;
        case command::values::copy_image: cur_step = create_render_step<transfer_copy_image>(out, step_index); break;
        case command::values::copy_buffer_image: cur_step = create_render_step<transfer_copy_buffer_image>(out, step_index); break;
        case command::values::copy_image_buffer: cur_step = create_render_step<transfer_copy_image_buffer>(out, step_index); break;
        case command::values::blit_linear: cur_step = create_render_step<transfer_blit_linear>(out, step_index); break;
        case command::values::blit_nearest: cur_step = create_render_step<transfer_blit_nearest>(out, step_index); break;
        case command::values::clear_color: cur_step = create_render_step<transfer_clear_color>(out, step_index); break;
        case command::values::clear_depth: cur_step = create_render_step<transfer_clear_depth>(out, step_index); break;
        default: break;
      }

      if (cur_step == nullptr) {
        utils::error{}("Invalid command parameter {}", static_cast<uint32_t>(step.cmd_params.type));
      }

      group.steps.push_back(cur_step);
    }

    {
      auto ptr = std::make_unique<execution_pass_end_instance>();
      ptr->type = step_interface::type::execution_pass;
      ptr->super = pass_index;

      auto ptr_raw = ptr.get();
      group.steps.push_back(ptr_raw);
      out.steps.emplace_back(std::move(ptr));
    }


    // для каждой группы создадим командные буферы
    // нужно еще прочитать настройки синхронизаций
    // по идее семафора это тоже ресурс = имя + пачка примитивов
    // как минимум у нас есть 1 внешняя семафора - имейдж эквайр

    for (const auto& name : pass.signal) {
      const uint32_t index = out.create_semaphore(name, frames_in_flight());
      const auto& sem = DS_ASSERT_ARRAY_GET(out.local_semaphores, index);
      for (uint32_t i = 0; i < group.frames.size(); ++i) {
        const uint32_t sem_index = i; // тот же кадр
        group.frames[i].signal.push_back(sem.handles[sem_index]);
      }
    }
  }

  // находим семафоры по которые указываем в качестве ожидания
  for (uint32_t i = 0; i < graph.passes.size(); ++i) {
    const uint32_t pass_index = graph.passes[i];
    const auto& pass = DS_ASSERT_ARRAY_GET(passes, pass_index);
    vk::PipelineStageFlags wait_for_stages{};
    if (pass.has_step_type(step_type::graphics)) {
      wait_for_stages = wait_for_stages | vk::PipelineStageFlagBits::eAllGraphics;
    }
    if (pass.has_step_type(step_type::compute)) {
      wait_for_stages = wait_for_stages | vk::PipelineStageFlagBits::eComputeShader;
    }
    if (pass.has_step_type(step_type::transfer)) {
      wait_for_stages = wait_for_stages | vk::PipelineStageFlagBits::eTransfer;
    }

    static_assert(step_type::count == 3);

    // тут походу не совпадают семафоры?
    auto& group = DS_ASSERT_ARRAY_GET(out.groups, i);
    for (const auto& name : pass.wait_for) {
      const uint32_t global_index = find_semaphore(name);
      if (global_index != invalid_resource_slot) {
        const auto& sem = DS_ASSERT_ARRAY_GET(semaphores, global_index);
        for (uint32_t j = 0; j < group.frames.size(); ++j) {
          const uint32_t sem_index = j; // тот же кадр
          group.frames[j].wait_for.push_back(sem.handles[sem_index]);
          group.frames[j].wait_for_stages.push_back(static_cast<uint32_t>(wait_for_stages));
        }

        continue;
      }

      const uint32_t local_index = out.find_semaphore(name);
      if (local_index != invalid_resource_slot) {
        // Локальная семафора пасса — зависимость ВНУТРИ кадра, поэтому ждём слот ТОГО ЖЕ кадра. Значит
        // сигналящий пасс обязан идти раньше в графе, иначе очередь встанет: проверяем это громко.
        const uint32_t signal_position = find_signal_position(this, graph, name);
        if (signal_position == invalid_resource_slot) {
          utils::error{}("Semaphore '{}' waited by pass '{}' is not signalled by any pass of graph '{}'", name, pass.name, graph.name);
        }
        if (signal_position >= i) {
          utils::error{}(
            "Pass '{}' waits semaphore '{}' signalled by a LATER pass of graph '{}': внутрикадровое "
            "ожидание требует, чтобы сигналящий пасс шёл раньше; для зависимости от предыдущего кадра "
            "используйте wait_previous",
            pass.name, name, graph.name);
        }

        const auto& sem = DS_ASSERT_ARRAY_GET(out.local_semaphores, local_index);
        for (uint32_t j = 0; j < group.frames.size(); ++j) {
          group.frames[j].wait_for.push_back(sem.handles[j]); // тот же кадр
          group.frames[j].wait_for_stages.push_back(static_cast<uint32_t>(wait_for_stages));
        }

        continue;
      }

      utils::error{}("Could not find semaphore resource '{}' for pass '{}'", name, pass.name);
    }

    // Кросс-кадровые ожидания идут ПОСЛЕ внутрикадровых: submit отрезает их хвост на первом кадре графа.
    for (const auto& name : pass.wait_previous) {
      const uint32_t local_index = out.find_semaphore(name);
      if (local_index == invalid_resource_slot) {
        utils::error{}("Could not find local semaphore '{}' for wait_previous of pass '{}'", name, pass.name);
      }
      add_previous_frame_wait(out, group, local_index, wait_for_stages);
    }
  }

  // Фиксация temporal-копий — в САМОМ КОНЦЕ кадра, а не сразу за пассом-писателем: копию может тронуть
  // любой более поздний пасс (тот же blit в свопчейн переводит её в transfer_src), и тогда следующие кадры
  // читали бы историю в layout, который дескриптор не обещал. В конце кадра состояние копии окончательное.
  if (!out.groups.empty()) {
    auto fixate = std::make_unique<temporal_fixate_instance>();
    for (uint32_t res_index = 0; res_index < resources.size(); ++res_index) {
      const auto& res = resources[res_index];
      if (res.history_depth == 0 || !is_resource_active(res_index)) {
        continue;
      }

      bool written_here = false;
      for (const uint32_t pass_index : graph.passes) {
        written_here = written_here || DS_ASSERT_ARRAY_GET(passes, pass_index).write.test(res_index);
      }
      if (!written_here) {
        continue; // этот граф ресурс не пишет — фиксировать нечего
      }

      if (res.history_usage == usage::values::count) {
        utils::error{}("Resource '{}' has history depth {} but no history usage resolved", res.name, res.history_depth);
      }
      fixate->targets.emplace_back(res_index, static_cast<uint32_t>(res.history_usage));
    }

    if (!fixate->targets.empty()) {
      auto ptr_raw = fixate.get();
      out.groups.back().steps.push_back(ptr_raw);
      out.steps.emplace_back(std::move(fixate));
    }
  }

  // Кросс-кадровый порядок ВЫВОДИТСЯ из объявленного чтения истории, а не пишется руками. Кадр N читает
  // копию, записанную кадром N-1, поэтому пасс-читатель обязан дождаться пасса-писателя предыдущего кадра.
  // Ожидание фенса тут не помогает: fence ждёт кадр N-frames_in_flight, а N-1 ещё в полёте.
  derive_history_ordering(this, out, graph);

  // так и дальше че? ну и все походу
  // наконецто... будем надеяться что это хотя бы сработает как надо
  return out;
}

void graphics_base::change_render_graph(const uint32_t index) {
  // п.2/п.3: своп активного графа. НЕ держим неактивные инстансы — целевой строим здесь, по запросу,
  // а старый уничтожаем после свопа. GPU-ресурсы НЕ пересоздаются: их used-set = объединение
  // resident-графов (compute_active_masks), значит своп между резидентными графами не трогает
  // ресурсы/дескрипторы — только graph-local Vulkan-объекты (pipelines/renderpasses/framebuffers/
  // command buffers/local semaphores). Пайплайны собираются из подготовленного assets-потоком SPIR-V.
  if (graph_filtered_ && index < graphs.size() && !is_graph_active(index)) {
    utils::warn("change_render_graph: graph '{}' is not resident; its resources may not have been created",
                DS_ASSERT_ARRAY_GET(graphs, index).name);
  }

  validate_conditional_passes(index);
  reset_pass_execution_state();

  auto next_graph = create_render_graph_instance(index);

  // Смена графа может происходить поверх уже отправленных кадров. Несколько кадров простоя
  // допустимы. Синхронизируемся ТОЛЬКО ожиданием fence'ов кадров этого graphics_base (не device/
  // queue-wide waitIdle): старый инстанс безопасно чистить, когда его submitted-кадры досчитаны.
  // Целевой строим ДО ожидания, чтобы простой был минимальным. fence'ы созданы signaled, так что
  // при первом (стартовом) вызове ожидание проходит мгновенно.
  wait_all_fences();

  auto old_graph = std::move(execution_graph);
  execution_graph = std::move(next_graph);
  current_render_graph_index = index;
  old_graph.clear();
}

bool graphics_base::presentable_state_stable() const {
  return presentation_engine_type != presentation_engine_type::main ||
         (presentation_engine_type == presentation_engine_type::main && current_presentable_state == static_cast<uint32_t>(vk::Result::eSuccess));
}

bool graphics_base::presentable_state_suboptimal() const {
  return presentation_engine_type == presentation_engine_type::main && current_presentable_state == static_cast<uint32_t>(vk::Result::eSuboptimalKHR);
}

bool graphics_base::presentable_state_waiting_host_event() const {
  return presentation_engine_type == presentation_engine_type::main && (current_presentable_state == static_cast<uint32_t>(vk::Result::eErrorOutOfDateKHR) || current_presentable_state == static_cast<uint32_t>(vk::Result::eErrorSurfaceLostKHR));
}

void graphics_ctx::prepare() {
  // тут нужно собрать текущие ресурсы и дескрипторы

  if (gpu_profiler != nullptr) {
    gpu_profiler->prepare_frame(base->current_frame_in_flight(), uint32_t(base->execution_graph.groups.size()));
  }

  resources.clear();
  resources.resize(base->resources.size());

  // вопрос как быть с usage? желательно все таки наследовать
  // заполнять usage при входе?.. короч пока как нибудь
  for (uint32_t i = 0; i < base->resources.size(); ++i) {
    const auto& base_res = base->resources[i];
    const auto& counter = DS_ASSERT_ARRAY_GET(base->counters, base_res.swap);
    const bool is_image = role::is_image(base_res.role);
    const uint32_t buffering = base_res.compute_buffering(base);

    const uint32_t cur_index = counter.get_value() % buffering;
    const auto& cur_handle = base_res.handles[cur_index];

    if (base_res.role == role::present) {
      const uint32_t cur_img_index = base->current_swapchain_image_index();
      resources[i].img = DS_ASSERT_ARRAY_GET(base->swapchain_images, cur_img_index);
      resources[i].subimg = cur_handle.subimage;
      resources[i].view = cur_handle.view;
      const auto [x, y] = base->swapchain_extent();
      resources[i].extent = {x, y, 1};
      resources[i].role = base_res.role;
      resources[i].mips = 1;
      resources[i].samples = 1;
      resources[i].usage_levels.fill(usage::undefined);
      continue;
    }

    const auto& base_res_container = DS_ASSERT_ARRAY_GET(base->resource_containers, cur_handle.index);

    if (is_image) {
      resources[i].img = std::bit_cast<VkImage>(base_res_container.handle);
      resources[i].subimg = cur_handle.subimage;
      resources[i].view = cur_handle.view;
      resources[i].extent = base_res_container.extent;
      resources[i].role = base_res.role;
      resources[i].mips = std::max(cur_handle.subimage.level_count, 1u);
      resources[i].samples = std::max(base_res.samples, 1u);
      resources[i].usage_levels.fill(usage::undefined);
    } else {
      resources[i].buf = std::bit_cast<VkBuffer>(base_res_container.handle);
      resources[i].subbuf = cur_handle.subbuffer;
      resources[i].view = VK_NULL_HANDLE;
      resources[i].extent = base_res_container.extent;
      resources[i].role = base_res.role;
      resources[i].mips = 1;
      resources[i].samples = 1;
      resources[i].usage_levels.fill(usage::undefined);
    }
  }

  const uint32_t cur_frame_index = base->current_frame_index();
  const uint32_t frames_in_flight_count = base->frames_in_flight();
  const uint32_t current_descriptor_index = cur_frame_index % frames_in_flight_count;

  descriptors.clear();
  descriptors.resize(base->descriptors.size(), VK_NULL_HANDLE);
  for (uint32_t i = 0; i < base->descriptors.size(); ++i) {
    descriptors[i] = base->descriptors[i].sets[current_descriptor_index];
  }
}

void graphics_ctx::draw() {
  if (!base->can_draw()) {
    return;
  }
  base->execution_graph.process(this, VK_NULL_HANDLE);
}

} // namespace painter
} // namespace devils_engine
