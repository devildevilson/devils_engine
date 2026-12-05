#include "world_ui.h"

#include <algorithm>
#include <cmath>

#include "devils_engine/visage/font.h"
#include "devils_engine/visage/header.h"

namespace devils_engine::pf05 {
namespace {

nk_color color8(const int r, const int g, const int b, const int a = 255) {
  return nk_rgba(r, g, b, a);
}

// The engine batch window capacity of this fixture: world_ui_transform_bytes in declare_values.tavl.
constexpr size_t max_windows = 16;

} // namespace

struct world_ui_builder::impl {
  struct hit_region {
    visage::screen_rect rect;
    size_t window_index;
  };

  world_ui_style style;
  visage::world_ui_batch batch;
  std::vector<hit_region> hit_regions;

  static visage::world_ui_options options(const world_ui_style& style) {
    const int font_px = std::max(1, int(std::lround(style.font_px)));
    return {.max_font_px = std::max(48, font_px), .default_font_px = font_px, .anti_aliasing = false};
  }

  impl(const visage::font_t& source, const world_ui_style requested_style)
    : style(requested_style), batch(*source.nkfont, options(requested_style)) {
    auto& context = batch.context();
    nk_style_default(&context);
    // nk_style_default restores the opaque window background; the batch needs it transparent, because Nuklear
    // emits it before the window userdata can be assigned. The visible panel is drawn after begin_window.
    context.style.window.fixed_background = nk_style_item_color(color8(0, 0, 0, 0));
    context.style.window.border_color = color8(0, 0, 0, 0);
    context.style.window.border = 0.0f;
    context.style.window.rounding = 3.0f;
    context.style.window.padding = nk_vec2(7.0f, 6.0f);
    context.style.window.spacing = nk_vec2(4.0f, 3.0f);
    context.style.text.color = color8(220, 228, 239);
    context.style.progress.normal = nk_style_item_color(color8(32, 40, 52, 245));
    context.style.progress.hover = context.style.progress.normal;
    context.style.progress.active = context.style.progress.normal;
    context.style.progress.cursor_normal = nk_style_item_color(color8(61, 200, 112, 255));
    context.style.progress.cursor_hover = context.style.progress.cursor_normal;
    context.style.progress.cursor_active = context.style.progress.cursor_normal;
    context.style.progress.rounding = 2.0f;
    context.style.progress.cursor_rounding = 2.0f;
  }

  void draw(const world_ui_window& window, const visage::world_ui_canvas& canvas) {
    auto& context = batch.context();
    const struct nk_rect bounds = canvas.pixels({0.0f, 0.0f, 1.0f, 1.0f});
    nk_fill_rect(canvas.commands(), bounds, 3.0f,
                 window.selected ? color8(20, 32, 46, 234) : color8(14, 19, 27, 224));
    nk_stroke_rect(canvas.commands(), bounds, 3.0f, window.selected ? 2.0f : 1.0f,
                   window.selected ? color8(92, 190, 232, 255) : color8(72, 92, 118, 240));
    const uint32_t image_count = std::min<uint32_t>(uint32_t(window.image_slots.size()), style.max_images);
    nk_layout_row_begin(&context, NK_STATIC, 20.0f, int(image_count + 1u));
    nk_layout_row_push(&context, style.size_px.x - 22.0f - float(image_count) * 22.0f);
    nk_label_colored(&context, window.name.c_str(), NK_TEXT_LEFT, color8(244, 247, 252));
    for (uint32_t image = 0; image < image_count; ++image) {
      nk_layout_row_push(&context, 18.0f);
      const uint32_t packed = visage::tex_id::pack(visage::gui_draw_mode::image, window.image_slots[image]);
      nk_image(&context, nk_image_id(int(packed)));
    }
    nk_layout_row_end(&context);

    nk_layout_row_dynamic(&context, 10.0f, 1);
    const nk_color health_color = window.health < 0.30f
      ? color8(224, 70, 70)
      : (window.health < 0.60f ? color8(236, 168, 58) : color8(61, 200, 112));
    context.style.progress.cursor_normal = nk_style_item_color(health_color);
    context.style.progress.cursor_hover = context.style.progress.cursor_normal;
    context.style.progress.cursor_active = context.style.progress.cursor_normal;
    nk_size health = nk_size(std::clamp(window.health, 0.0f, 1.0f) * 1000.0f + 0.5f);
    nk_progress(&context, &health, 1000, NK_FIXED);

    const uint32_t field_count = std::min<uint32_t>(uint32_t(window.fields.size()), style.max_fields);
    const auto channel = [](const float value) { return int(std::clamp(value, 0.0f, 1.0f) * 255.0f + 0.5f); };
    for (uint32_t field_index = 0; field_index < field_count; ++field_index) {
      const auto& field = window.fields[field_index];
      nk_layout_row_begin(&context, NK_DYNAMIC, 17.0f, 2);
      nk_layout_row_push(&context, 0.42f);
      nk_label_colored(&context, field.label.c_str(), NK_TEXT_LEFT, color8(130, 145, 164));
      nk_layout_row_push(&context, 0.58f);
      nk_label_colored(&context, field.value.c_str(), NK_TEXT_RIGHT,
                       color8(channel(field.color.r), channel(field.color.g), channel(field.color.b),
                              channel(field.color.a)));
      nk_layout_row_end(&context);
    }
  }
};

world_ui_builder::world_ui_builder(const visage::font_t& font, const world_ui_style style)
  : state_(std::make_unique<impl>(font, style)) {}

world_ui_builder::~world_ui_builder() noexcept = default;
world_ui_builder::world_ui_builder(world_ui_builder&&) noexcept = default;
world_ui_builder& world_ui_builder::operator=(world_ui_builder&&) noexcept = default;

void world_ui_builder::build(
  const std::span<const world_ui_window> windows,
  const glm::mat4& view_projection,
  const uint32_t viewport_width,
  const uint32_t viewport_height) {
  auto& out = *state_;
  out.hit_regions.clear();
  out.batch.begin();
  const glm::vec2 viewport{float(viewport_width), float(viewport_height)};
  const auto& style = out.style;
  const size_t window_count = std::min(windows.size(), max_windows);
  for (size_t i = 0; i < window_count; ++i) {
    const auto& window = windows[i];
    if (!window.visible) continue;
    const visage::world_anchor anchor{
      .position = window.anchor,
      .pixel_offset = {-style.size_px.x * 0.5f, -style.size_px.y - style.anchor_gap_px},
      .reference_distance = style.reference_distance,
      .min_scale = style.min_scale,
      .max_scale = style.max_scale,
      .fade_start = style.fade_start_distance,
      .fade_end = style.fade_end_distance};
    const auto placement = visage::place_above(anchor, style.size_px, viewport);
    if (const auto rect = visage::project_window(placement, view_projection, viewport)) {
      out.hit_regions.push_back({*rect, i});
    }
    if (const auto canvas = out.batch.begin_window(window.id, style.size_px, placement)) out.draw(window, *canvas);
    out.batch.end_window();
  }
  out.batch.convert(viewport_width, viewport_height);
}

std::optional<size_t> world_ui_builder::hit_test(const glm::vec2 cursor_px) const noexcept {
  const impl::hit_region* nearest = nullptr;
  for (const auto& region : state_->hit_regions) {
    const auto& rect = region.rect;
    if (cursor_px.x < rect.min.x || cursor_px.x > rect.max.x || cursor_px.y < rect.min.y || cursor_px.y > rect.max.y)
      continue;
    if (nearest == nullptr || rect.depth < nearest->rect.depth) nearest = &region;
  }
  return nearest == nullptr ? std::nullopt : std::optional<size_t>{nearest->window_index};
}

std::span<const world_ui_vertex> world_ui_builder::vertices() const noexcept { return state_->batch.vertices(); }
std::span<const visage::gui_index_t> world_ui_builder::indices() const noexcept { return state_->batch.indices(); }
std::span<const visage::gui_draw_command_t> world_ui_builder::commands() const noexcept {
  return state_->batch.commands();
}
std::span<const world_ui_transform> world_ui_builder::transforms() const noexcept { return state_->batch.transforms(); }

} // namespace devils_engine::pf05
