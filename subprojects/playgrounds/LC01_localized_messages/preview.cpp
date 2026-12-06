#include "preview.h"
#include "inline_message.h"

#include <array>
#include <chrono>
#include <cstring>
#include <memory>
#include <optional>
#include <span>
#include <thread>
#include <utility>
#include <vector>

#include <devils_engine/bindings/critical_error.h>
#include <devils_engine/input/core.h>
#include <devils_engine/input/events.h>
#include <devils_engine/lyricist/lua_catalog.h>
#include <devils_engine/painter/assets_base.h>
#include <devils_engine/painter/auxiliary.h>
#include <devils_engine/painter/graphics_base.h>
#include <devils_engine/painter/makers.h>
#include <devils_engine/painter/system_info.h>
#include <devils_engine/painter/vulkan_header.h>
#include <devils_engine/playground/render_resources.h>
#include <devils_engine/utils/error.h>
#include <devils_engine/utils/log.h>
#include <devils_engine/visage/font.h>
#include <devils_engine/visage/font_resource.h>
#include <devils_engine/visage/header.h>
#include <devils_engine/visage/system.h>
#include <devils_engine/visage/user_interface.h>

namespace devils_engine::lc01 {
namespace {

constexpr std::string_view graph_name = "lc01_ui";
constexpr uint32_t preview_width = 1000;
constexpr uint32_t preview_height = 720;
float pending_scroll_y = 0.0f;

void input_error(const int code, const char* message) noexcept {
  utils::warn("LC01 input error {}: {}", code, message);
}

void mouse_button(GLFWwindow*, const int button, const int action, const int) noexcept {
  input::events::update_mouse_button(button, action);
}

void mouse_scroll(GLFWwindow*, const double, const double y) noexcept {
  pending_scroll_y += float(y);
}

void keyboard(GLFWwindow* window, const int key, const int, const int action, const int) noexcept {
  if (key == input::glfw_key_from_canonical("escape") && action == input::key_state::press) {
    input::set_should_close(window, true);
  }
}

vk::UniqueInstance create_instance() {
  vk::ApplicationInfo app;
  app.pApplicationName = "LC01 Localized messages";
  app.pEngineName = "devils_engine";
  app.apiVersion = VK_API_VERSION_1_0;
  vk::InstanceCreateInfo info;
  info.pApplicationInfo = &app;
  info.ppEnabledExtensionNames = input::get_required_instance_extensions(&info.enabledExtensionCount);
  return vk::createInstanceUnique(info);
}

vk::UniqueDevice create_device(const vk::Instance instance, const painter::physical_device_data& physical,
                               const painter::device_queue_plan& plan) {
  painter::device_maker maker(instance);
  maker.beginDevice(physical.handle);
  for (uint32_t i = 0; i < plan.request_count; ++i) {
    maker.createQueue(plan.requests[i].family, plan.requests[i].count);
  }
  maker.features(vk::PhysicalDevice(physical.handle).getFeatures());
  maker.setExtensions(painter::default_device_extensions);
  return vk::UniqueDevice(vk::Device(maker.create({}, "lc01.device")), {nullptr});
}

struct wait_for_gpu {
  vk::Device device;
  ~wait_for_gpu() {
    (void)VULKAN_HPP_DEFAULT_DISPATCHER.vkDeviceWaitIdle(device);
  }
};

void bind_font_texture(painter::graphics_base& base, const painter::assets_base& assets, const std::span<const uint32_t> font_slots) {
  const auto slot = base.find_descriptor("ui_textures");
  if (slot == painter::invalid_resource_slot) utils::error{}("LC01 missing ui_textures descriptor");
  const auto& descriptor = base.descriptors[slot];
  std::vector<vk::DescriptorImageInfo> images(
    descriptor.texture_count, {vk::Sampler{}, assets.default_texture_view(), vk::ImageLayout::eShaderReadOnlyOptimal});
  for (const auto font_slot : font_slots) {
    if (font_slot >= descriptor.texture_count || font_slot >= assets.texture_slots.size()) {
      utils::error{}("LC01 font texture slot {} outside {} descriptors", font_slot, descriptor.texture_count);
    }
    images[font_slot].imageView = assets.texture_slots[font_slot].view;
  }
  for (const auto set : descriptor.sets) {
    if (set == VK_NULL_HANDLE) continue;
    vk::WriteDescriptorSet write;
    write.dstSet = set;
    write.dstBinding = uint32_t(descriptor.layout.size());
    write.descriptorCount = descriptor.texture_count;
    write.descriptorType = vk::DescriptorType::eSampledImage;
    write.pImageInfo = images.data();
    vk::Device(base.device).updateDescriptorSets(write, nullptr);
  }
}

uint8_t* mapped_buffer(painter::graphics_base& base, const std::string_view name, const size_t bytes) {
  const auto slot = base.find_resource(name);
  if (slot == painter::invalid_resource_slot) utils::error{}("LC01 missing buffer '{}'", name);
  const auto frame = base.get_current_buffer_resource_frame(slot);
  if (frame.mapped == nullptr || bytes > frame.sub.size) {
    utils::error{}("LC01 cannot write '{}': capacity {}, requested {}", name, frame.sub.size, bytes);
  }
  return static_cast<uint8_t*>(frame.mapped) + frame.sub.offset;
}

void upload(painter::graphics_base& base, const visage::user_interface& ui, const uint32_t width, const uint32_t height) {
  const std::array viewport{float(width), float(height), 0.0f, 0.0f};
  std::memcpy(mapped_buffer(base, "ui_viewport_buffer", sizeof(viewport)), viewport.data(), sizeof(viewport));
  const auto vertices = ui.vertices();
  const auto indices = ui.indices();
  const auto commands = ui.commands();
  const auto count = uint32_t(commands.size());
  if (!vertices.empty()) std::memcpy(mapped_buffer(base, "ui_vertices", vertices.size()), vertices.data(), vertices.size());
  if (!indices.empty()) std::memcpy(mapped_buffer(base, "ui_indices", indices.size()), indices.data(), indices.size());
  auto* command_bytes = mapped_buffer(base, "ui_commands", sizeof(count) + commands.size_bytes());
  std::memcpy(command_bytes, &count, sizeof(count));
  if (!commands.empty()) std::memcpy(command_bytes + sizeof(count), commands.data(), commands.size_bytes());
}

class preview_ui {
public:
  preview_ui(const lyricist::catalog& catalog, const lyricist::language_id language, const visage::font_t& font,
             const visage::font_t& italic, const std::string& script)
    : catalog_(catalog), adapter_(catalog, language, read_entity), shared_(&font), ui_(shared_) {
    auto& env = ui_.script_env();
    auto& inline_draw = inline_draw_.emplace(ui_, italic);
    adapter_.bind(env);
    env.set_function("select_language", &preview_ui::select_language, this);
    env.set_function("draw_message", &inline_message::draw, &inline_draw);
    env.set_function("draw_message_button", &inline_message::button, &inline_draw);
    env.set_function("show_message_tooltip", &inline_message::show_tooltip, &inline_draw);
    env["outline_gutter"] = outline_gutter;
    env["initial_language"] = language == *catalog.find_language("ru") ? "ru" : "en";
    env["actor"] = lyricist::entity_ref{"character_ref", 1};
    env["envoy"] = lyricist::entity_ref{"character_ref", 4};
    env["marshal"] = lyricist::entity_ref{"character_ref", 5};
    env["faction"] = lyricist::entity_ref{"faction_ref", 2};
    env["hidden_faction"] = lyricist::entity_ref{"faction_ref", 3};
    const auto result = ui_.script_state().safe_script(script, env, sol::script_pass_on_error, "@ui/preview.lua");
    bindings::rethrow_critical_error(ui_.script_state().lua_state());
    if (!result.valid()) {
      const sol::error error = result;
      utils::error{}("LC01 failed to load ui/preview.lua: {}", error.what());
    }
    ui_.set_entry_point(result.get<sol::object>());
    auto& window = ui_.ctx_native()->style.window;
    window.padding = nk_vec2(18, 14);
    window.spacing = nk_vec2(8, 5);
  }

  bool update(const visage::input_snapshot_t& pointer, const uint32_t width, const uint32_t height,
              const size_t elapsed, const size_t timestamp) {
    ui_.set_env_number("viewport_width", width);
    ui_.set_env_number("viewport_height", height);
    nk_window_set_bounds(ui_.ctx_native(), "localization", nk_rect(0, 0, float(width), float(height)));
    ui_.input(pointer);
    return ui_.update(elapsed, timestamp, 0);
  }

  visage::user_interface& ui() {
    return ui_;
  }

private:
  void select_language(const std::string& code) {
    const auto language = catalog_.find_language(code);
    if (!language) utils::error{}("LC01 expected a compiled language, got '{}'", code);
    adapter_.select_language(*language);
  }

  const lyricist::catalog& catalog_;
  lyricist::lua_catalog adapter_;
  std::optional<inline_message> inline_draw_;
  visage::system shared_;
  visage::user_interface ui_;
};

float test_text_width(const nk_handle, const float height, const char* text, const int length) {
  return float(nk_utf_len(text, length)) * height * 0.5f;
}

float test_italic_width(const nk_handle handle, const float height, const char* text, const int length) {
  return 0.9f * test_text_width(handle, height, text, length);
}

const nk_command_text& require_text(nk_context& context, const std::string_view expected) {
  const nk_command* command;
  std::string observed;
  nk_foreach(command, &context) {
    if (command->type != NK_COMMAND_TEXT) continue;
    const auto& text = *reinterpret_cast<const nk_command_text*>(command);
    const std::string_view label(text.string, size_t(text.length));
    if (label == expected) return text;
    observed += " [" + std::string(label) + "]";
  }
  utils::error{}("LC01 UI verification: missing text command '{}'. Observed:{}", expected, observed);
}

void verify_outline_clearance(nk_context& context) {
  int left = 0;
  int right = 0;
  size_t buttons = 0;
  size_t portraits = 0;
  bool portrait_at_gutter = false;
  const nk_command* command;
  nk_foreach(command, &context) {
    if (command->type == NK_COMMAND_SCISSOR) {
      const auto& clip = *reinterpret_cast<const nk_command_scissor*>(command);
      left = clip.x;
      right = clip.x + clip.w;
    } else if (command->type == NK_COMMAND_RECT) {
      const auto& rect = *reinterpret_cast<const nk_command_rect*>(command);
      if (rect.rounding == 0 || rect.line_thickness == 0) continue;
      ++buttons;
      if (rect.x <= left || rect.x + rect.w >= right) {
        utils::error{}("LC01 UI verification: button [{}, {}) uses the scissor edge [{}, {})",
                       rect.x, rect.x + rect.w, left, right);
      }
    } else if (command->type == NK_COMMAND_RECT_FILLED) {
      const auto& rect = *reinterpret_cast<const nk_command_rect_filled*>(command);
      if (rect.rounding != 4 || (rect.w != 38 && rect.w != 54)) continue;
      ++portraits;
      portrait_at_gutter |= rect.x == left + int(outline_gutter);
      if (rect.x <= left || rect.x + rect.w >= right) {
        utils::error{}("LC01 UI verification: portrait [{}, {}) uses the scissor edge [{}, {})",
                       rect.x, rect.x + rect.w, left, right);
      }
    }
  }
  if (buttons < 4 || portraits < 3 || !portrait_at_gutter) {
    utils::error{}("LC01 UI verification: expected four button outlines and three portrait frames, including one at the leading gutter");
  }
}

} // namespace

void verify_preview(const lyricist::catalog& catalog, const lyricist::language_id russian) {
  playground::render_resources resources(LC01_RESOURCE_ROOT);
  visage::font_t font{};
  font.nkfont = std::make_unique<nk_user_font>();
  font.nkfont->height = 22;
  font.nkfont->width = &test_text_width;
  visage::font_t italic{};
  italic.nkfont = std::make_unique<nk_user_font>(*font.nkfont);
  italic.nkfont->texture.id = 1;
  italic.nkfont->width = &test_italic_width;
  preview_ui preview(catalog, russian, font, italic, resources.text("ui/preview"));
  auto& nk = *preview.ui().ctx_native();
  auto frame = [&](const visage::input_snapshot_t& pointer) {
    nk_clear(&nk);
    if (!preview.update(pointer, preview_width, preview_height, 16000, 0)) utils::error{}("LC01 UI verification: Lua frame failed");
  };
  auto pointer_at = [&](const std::string_view text) {
    const auto& command = require_text(nk, text);
    visage::input_snapshot_t pointer;
    pointer.mouse_x = float(command.x + int(command.w) / 2);
    pointer.mouse_y = float(command.y + int(command.h) / 2);
    return pointer;
  };
  auto click = [&](const std::string_view text) {
    auto pointer = pointer_at(text);
    pointer.mouse_left = true;
    frame(pointer);
    pointer.mouse_left = false;
    frame(pointer);
    frame({});
  };

  frame({});
  verify_outline_clearance(nk);
  const int wide_span = require_text(nk, "башня.").y - require_text(nk, "Вдоль").y;
  const auto& normal = require_text(nk, "Привратник");
  const auto& italic_text = require_text(nk, "долгую");
  const auto& bold = require_text(nk, "пропавшую");
  const int scout_y = require_text(nk, "Разведчица").y;
  const int envoy_y = require_text(nk, "Мара Тихая").y;
  const int marshal_y = require_text(nk, "Маршал").y;
  if (wide_span <= 0 || italic_text.font->texture.id != 1 || bold.header.userdata.id == normal.header.userdata.id ||
      envoy_y - scout_y <= 29 || marshal_y - envoy_y <= envoy_y - scout_y) {
    utils::error{}("LC01 UI verification: expected wrapping, different text styles and icon-dependent line heights");
  }

  click("«Альрик Безземельный»");
  (void)require_text(nk, "«Альрик Безземельный»  #5");
  click("Сузить");
  (void)require_text(nk, "Расширить");
  const int narrow_span = require_text(nk, "башня.").y - require_text(nk, "Вдоль").y;
  if (narrow_span <= wide_span) utils::error{}("LC01 UI verification: narrow column did not add lines");
  click("Расширить");
  const int initial_y = require_text(nk, "Хроника").y;
  auto wheel = pointer_at("Привратник");
  wheel.scroll_y = -1;
  frame(wheel);
  wheel.scroll_y = 0;
  frame(wheel);
  if (require_text(nk, "Хроника").y >= initial_y) {
    utils::error{}("LC01 UI verification: wheel did not scroll the wrapped text");
  }
  wheel.scroll_y = -12;
  for (int i = 0; i < 8; ++i) {
    frame(wheel);
  }
  (void)require_text(nk, "Конец");
  wheel.scroll_y = 12;
  for (int i = 0; i < 8; ++i) {
    frame(wheel);
  }
  click("Сузить");
  wheel.scroll_y = -12;
  for (int i = 0; i < 12; ++i) {
    frame(wheel);
  }

  // Reassemble only the drawn pieces after "слово:" and check that the long UTF-8 word uses several lines.
  const auto long_message = catalog.format(russian, *catalog.find("wrap.long_word")).plain_text();
  auto remaining = std::string_view(long_message).substr(long_message.rfind(' ') + 1);
  const auto& prefix = require_text(nk, "слово:");
  int pieces = 0;
  int previous_y = prefix.y;
  const nk_command* command;
  for (command = nk__next(&nk, &prefix.header); command != nullptr && !remaining.empty(); command = nk__next(&nk, command)) {
    if (command->type != NK_COMMAND_TEXT) continue;
    const auto& text = *reinterpret_cast<const nk_command_text*>(command);
    const auto piece = std::string_view(text.string, size_t(text.length));
    if (piece.empty() || !remaining.starts_with(piece) || text.y <= previous_y) break;
    remaining.remove_prefix(piece.size());
    previous_y = text.y;
    ++pieces;
  }
  if (pieces < 2 || !remaining.empty()) {
    utils::error{}("LC01 UI verification: expected the whole long UTF-8 word on at least two lines");
  }

  click("Базовые сообщения");
  const auto& label = require_text(nk, "«Дом Пепла»");
  bool shield_before_label = false;
  nk_foreach(command, &nk) {
    if (command == &label.header) break;
    if (command->type == NK_COMMAND_POLYGON_FILLED) {
      const auto& shield = *reinterpret_cast<const nk_command_polygon_filled*>(command);
      shield_before_label = shield.points[0].x < label.x && shield.points[0].y >= label.y - 3;
    }
  }
  const auto negative = require_text(nk, "-4.25").foreground;
  (void)require_text(nk, "12.50%");
  if (!shield_before_label || negative.g <= negative.r) {
    utils::error{}("LC01 UI verification: expected shield before the opening quote and favorable negative value");
  }

  frame(pointer_at("стойкости"));
  (void)require_text(nk, "Стойкость помогает сохранять самообладание.");
  (void)require_text(nk, "Поменять знак");
  frame({});

  click("«Дом Пепла»");
  (void)require_text(nk, "«Дом Пепла»  #2");
  click("Поменять знак");
  const auto positive = require_text(nk, "4.25").foreground;
  if (positive.r <= positive.g) utils::error{}("LC01 UI verification: expected unfavorable positive value");
  click("Скрыть фракцию");
  (void)require_text(nk, "«неизвестная");
  (void)require_text(nk, "реликвия.");
  (void)require_text(nk, "княгине");
  (void)require_text(nk, "Ирине");
  click("Следующее количество");
  (void)require_text(nk, "реликвии.");
  click("Следующее количество");
  (void)require_text(nk, "реликвий.");
  click("Сменить обращение");
  (void)require_text(nk, "Позвать");
  click("Ирину");
  (void)require_text(nk, "Ирину  #1");
  click("English");
  (void)require_text(nk, "Majesty");
  (void)require_text(nk, "relics");

  auto& lua = preview.ui().script_state();
  const auto probe = lua.safe_script(R"(
    local key = l.key("journal.relics_report")
    return function()
      if nk.begin("localization", {0, 0, viewport_width, viewport_height}, nk.panel_flags.no_scrollbar) then
        draw_message(l(key, {count = "3"}).fragments, {})
        draw_message(l(key, {count = 3}).fragments, {})
      end
      nk.fin()
    end
  )",
                                     preview.ui().script_env(), sol::script_pass_on_error, "@lc01_localization_error_probe");
  bindings::rethrow_critical_error(lua.lua_state());
  if (!probe.valid()) {
    const sol::error error = probe;
    utils::error{}("LC01 UI verification: localization error probe failed to load: {}", error.what());
  }
  preview.ui().set_entry_point(probe.get<sol::object>());
  for (int i = 0; i < 4; ++i) {
    frame({});
    (void)require_text(nk, "[journal.relics_report]");
    (void)require_text(nk, "relics");
  }
}

int show_preview(const lyricist::catalog& catalog, const lyricist::language_id language, const uint32_t frames) {
  input::init input_runtime(&input_error);
  input::events::init();
  constexpr int left_mouse_button = 0;
  input::events::set_mouse_button("preview_select", left_mouse_button);
  painter::load_dispatcher1();

  const auto instance = create_instance();
  painter::load_dispatcher2(*instance);
  const std::unique_ptr<GLFWwindow, decltype(&input::destroy)> window(
    input::create_window(preview_width, preview_height, "LC01 · Localized messages"), &input::destroy);
  input::set_window_callback(window.get(), &mouse_button);
  input::set_window_callback(window.get(), &mouse_scroll);
  pending_scroll_y = 0;
  input::set_window_callback(window.get(), &keyboard);
  VkSurfaceKHR raw_surface = VK_NULL_HANDLE;
  if (input::create_window_surface(*instance, window.get(), nullptr, &raw_surface) != VK_SUCCESS) {
    utils::error{}("LC01 could not create window surface");
  }
  const vk::UniqueSurfaceKHR surface(vk::SurfaceKHR(raw_surface), {*instance});

  painter::system_info system(*instance);
  system.check_devices_surface_capability(*surface);
  const auto physical = system.choose_physical_device();
  const auto plan = painter::make_device_queue_plan(physical);
  const auto device = create_device(*instance, physical, plan);
  painter::load_dispatcher3(*device);
  const auto queues = painter::device_queues::get(*device, plan);

  playground::render_resources resources(LC01_RESOURCE_ROOT, LC01_SHARED_ROOT, {},
                                         {{0x0400, 0x0460}, {0x00a0, 0x0100}, {0x2018, 0x201f}, {0x2192, 0x2193}});
  painter::graphics_base base(*instance, *device, physical.handle, painter::presentation_engine_type::main);
  base.create_allocator();
  base.create_command_pool(queues.graphics);
  base.create_descriptor_pool();
  base.get_or_create_pipeline_cache(nullptr, {});
  base.set_startup_graph(std::string(graph_name));
  auto config = resources.prepare(base);
  if (base.commit_parsed_resources(config) != 0) utils::error{}("LC01 could not commit render graph");
  auto [width, height] = input::framebuffer_size(window.get());
  base.set_surface(*surface, width, height);
  base.resize_viewport(width, height);
  base.populate_constant_default_values();
  const auto graph = base.find_render_graph(graph_name);
  if (graph == painter::invalid_resource_slot) utils::error{}("LC01 missing render graph '{}'", graph_name);
  base.change_render_graph(graph);

  painter::assets_base assets(*device, physical.handle);
  assets.create_fence();
  assets.create_allocator(*instance);
  assets.create_command_buffer(queues.transfer, queues.graphics);
  assets.set_graphics_base(&base);
  assets.create_default_texture();
  const auto font_handle = resources.load_overlay_font(assets);
  auto* font = font_handle.get<visage::font_resource>();
  font->font()->set_texture_id(font->gpu_index);
  const auto italic_handle = resources.load_overlay_font(assets, "fonts/crimson.italic");
  auto* italic = italic_handle.get<visage::font_resource>();
  italic->font()->set_texture_id(italic->gpu_index);
  const std::array font_slots{font->gpu_index, italic->gpu_index};
  bind_font_texture(base, assets, font_slots);

  preview_ui preview(catalog, language, *font->font(), *italic->font(), resources.text("ui/preview"));
  auto& ui = preview.ui();

  painter::graphics_ctx context;
  context.base = &base;
  context.assets = &assets;
  const wait_for_gpu idle{*device};
  using clock = std::chrono::steady_clock;
  const auto start = clock::now();
  auto previous = start;
  for (uint32_t drawn = 0; !input::should_close(window.get()) && (frames == 0 || drawn < frames);) {
    input::poll_events();
    const auto now = clock::now();
    const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(now - previous).count();
    const auto timestamp = std::chrono::duration_cast<std::chrono::microseconds>(now - start).count();
    previous = now;
    input::events::update(size_t(elapsed));

    const auto [next_width, next_height] = input::framebuffer_size(window.get());
    if (next_width != 0 && next_height != 0 && (width != next_width || height != next_height)) {
      device->waitIdle();
      width = next_width;
      height = next_height;
      base.resize_viewport(width, height);
      bind_font_texture(base, assets, font_slots);
    }
    if (next_width == 0 || next_height == 0 || !base.can_draw()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(8));
      continue;
    }

    const auto [mouse_x, mouse_y] = input::cursor_pos(window.get());
    const auto [window_width, window_height] = input::window_size(window.get());
    visage::input_snapshot_t pointer;
    pointer.mouse_x = window_width == 0 ? -1.0f : float(mouse_x * width / window_width);
    pointer.mouse_y = window_height == 0 ? -1.0f : float(mouse_y * height / window_height);
    pointer.mouse_left = input::events::is_pressed("preview_select");
    pointer.scroll_y = std::exchange(pending_scroll_y, 0.0f);
    if (!preview.update(pointer, width, height, size_t(elapsed), size_t(timestamp)) ||
        !ui.convert() || ui.commands().empty()) {
      utils::error{}("LC01 did not produce Nuklear drawing commands at frame {}", drawn + 1);
    }
    base.prepare_frame();
    upload(base, ui, width, height);
    context.prepare();
    context.draw();
    base.submit_frame();
    ++drawn;
  }
  return 0;
}

} // namespace devils_engine::lc01
