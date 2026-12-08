#include "devils_engine/visage/world_ui.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <limits>
#include <string>
#include <vector>

#include "devils_engine/utils/error.h"

namespace devils_engine {
namespace visage {
namespace {

void* nk_allocate(nk_handle, void*, const size_t size) { return std::malloc(size); }
void nk_release(nk_handle, void* memory) { std::free(memory); }

} // namespace

world_ui_transform place_on_surface(const utils::world_surface& surface, const glm::vec2 size_px) {
  return {glm::vec4(surface.top_left, float(utils::shared::world_ui_mode_surface)),
          glm::vec4(surface.across, size_px.x), glm::vec4(surface.down, size_px.y), glm::vec4(0.0f)};
}

world_ui_transform place_on_screen(const glm::vec2 clip_scale, const glm::vec2 size_px) {
  return {glm::vec4(0.0f, 0.0f, 0.0f, float(utils::shared::world_ui_mode_screen)),
          glm::vec4(clip_scale, 0.0f, size_px.x), glm::vec4(0.0f, 0.0f, 0.0f, size_px.y), glm::vec4(0.0f)};
}

world_ui_transform place_above(const world_anchor& anchor, const glm::vec2 size_px, const glm::vec2 viewport_px) {
  const float reference = std::max(anchor.reference_distance, .001f);
  const float min_scale = std::max(anchor.min_scale, .01f);
  const float max_scale = std::max(anchor.max_scale, min_scale);
  const float fade_start = std::max(anchor.fade_start, 0.0f);
  const float fade_end = std::max(anchor.fade_end, fade_start + .001f);
  return {glm::vec4(anchor.position, float(utils::shared::world_ui_mode_anchor)),
          glm::vec4(anchor.pixel_offset, fade_start, fade_end), glm::vec4(reference, min_scale, max_scale, 0.0f),
          glm::vec4(glm::max(viewport_px, glm::vec2(1.0f)), size_px)};
}

std::optional<screen_rect> project_window(const world_ui_transform& window, const glm::mat4& view_projection,
                                          const glm::vec2 viewport_px) {
  const bool anchored = utils::shared::world_ui_mode_of(window) == utils::shared::world_ui_mode_anchor;
  const glm::vec2 size = anchored ? glm::vec2(window.viewport.z, window.viewport.w)
                                  : glm::vec2(window.across_width.w, window.down_height.w);
  const std::array corners{glm::vec2(0.0f), glm::vec2(size.x, 0.0f), glm::vec2(0.0f, size.y), size};
  std::optional<screen_rect> result;
  for (const auto corner : corners) {
    float fade = 1.0f;
    const auto clip = utils::shared::world_ui_clip_position(window, corner, view_projection, fade);
    if (fade <= 0.0f || clip.w <= 0.0f) return std::nullopt;
    const glm::vec2 screen = (glm::vec2(clip) / clip.w * .5f + .5f) * viewport_px;
    if (!result) result = screen_rect{screen, screen, clip.w};
    result->min = glm::min(result->min, screen);
    result->max = glm::max(result->max, screen);
  }
  return result;
}

float measure_cap_centre(const nk_user_font& font, const nk_rune letter) {
  if (font.query == nullptr) utils::error{}("visage world UI: the font has no glyph query to measure its capitals");
  constexpr float height = 100.0f;
  nk_user_font_glyph glyph{};
  font.query(font.userdata, height, &glyph, letter, 0);
  if (!(glyph.height > 0.0f))
    utils::error{}("visage world UI: the font has no glyph U+{:04X} to measure its capitals", uint32_t(letter));
  return (glyph.offset.y + glyph.height * .5f) / height;
}

struct world_ui_batch::impl {
  struct window_origin {
    float x;
    float width;
  };

  world_ui_options options;
  // Шрифт face размера px лежит в fonts[face * stride + px]; нулевой размер не используется.
  std::vector<nk_user_font> fonts;
  std::vector<float> cap_centres;
  size_t stride = 0;
  nk_allocator allocator{};
  nk_context context{};
  nk_buffer draw_commands{};
  nk_buffer vertex_data{};
  nk_buffer index_data{};
  std::vector<window_origin> origins;
  std::vector<world_ui_vertex> vertices;
  std::vector<gui_index_t> indices;
  std::vector<gui_draw_command_t> commands;
  std::vector<world_ui_transform> transforms;
  std::string name;
  float next_x = 0.0f;
  bool open = false;
  std::optional<world_ui_pointer> pointer; // Указатель кадра, ещё не отданный окну.
  bool fed = true; // Ввод этого кадра уже передан Nuklear.
  bool converted = true; // Прошлый кадр прошёл convert (и nk_clear).

  impl(const std::span<const world_ui_face> faces, const world_ui_options requested) : options(requested) {
    if (options.max_font_px < 1 || options.default_font_px < 1 || options.default_font_px > options.max_font_px)
      utils::error{}("visage world UI: font sizes 1..{} must contain the default size {}", options.max_font_px,
                     options.default_font_px);
    if (!(options.reference_height >= 0.0f) || !std::isfinite(options.reference_height))
      utils::error{}("visage world UI: reference height {} px must be finite and not negative (0 — window pixels)",
                     options.reference_height);
    if (faces.empty()) utils::error{}("visage world UI: no fonts");
    stride = size_t(options.max_font_px) + 1;
    fonts.reserve(faces.size() * stride);
    for (size_t face = 0; face < faces.size(); ++face) {
      const auto& source = faces[face];
      if (source.font == nullptr || source.font->width == nullptr)
        utils::error{}("visage world UI: font {} of {} has no width callback", face, faces.size());
      if (!(source.cap_centre >= 0.0f && source.cap_centre <= 1.0f))
        utils::error{}("visage world UI: font {} cap centre {} is outside [0, 1]", face, source.cap_centre);
      for (size_t px = 0; px < stride; ++px) {
        fonts.push_back(*source.font);
        fonts.back().height = float(px);
      }
      cap_centres.push_back(source.cap_centre);
    }
    allocator.alloc = &nk_allocate;
    allocator.free = &nk_release;
    if (!nk_init(&context, &allocator, &fonts[size_t(options.default_font_px)]))
      utils::error{}("visage world UI: Nuklear context initialization failed");
    // Nuklear рисует фон окна внутри nk_begin, до того как окну можно назначить userdata, и такой
    // фон попадает в команду предыдущего окна. Поэтому собственный фон окна прозрачен: видимую
    // панель потребитель рисует после begin_window.
    context.style.window.fixed_background = nk_style_item_color(nk_rgba(0, 0, 0, 0));
    context.style.window.border_color = nk_rgba(0, 0, 0, 0);
    context.style.window.border = 0.0f;
    nk_buffer_init(&draw_commands, &allocator, 4096);
    nk_buffer_init(&vertex_data, &allocator, 16384);
    nk_buffer_init(&index_data, &allocator, 8192);
  }

  ~impl() {
    nk_buffer_free(&index_data);
    nk_buffer_free(&vertex_data);
    nk_buffer_free(&draw_commands);
    nk_free(&context);
  }
};

world_ui_canvas::world_ui_canvas(nk_command_buffer* commands, const world_ui_batch& batch, const float origin_x,
                                 const glm::vec2 size, const float scale, const std::optional<glm::dvec2> pointer)
  : commands_(commands), batch_(&batch), origin_x_(origin_x), size_(size), scale_(scale), pointer_(pointer) {}

int world_ui_canvas::font_px(const float size) const { return int(std::lround(size * scale_)); }

struct nk_rect world_ui_canvas::pixels(const ui_rect area) const {
  return nk_rect(origin_x_ + area.x * size_.x, area.y * size_.y, area.w * size_.x, area.h * size_.y);
}

void world_ui_canvas::fill(const ui_rect area, const nk_color paint, const float radius) const {
  const float x = std::clamp(area.x, 0.0f, 1.0f);
  const float y = std::clamp(area.y, 0.0f, 1.0f);
  const float w = std::clamp(area.x + area.w, x, 1.0f) - x;
  const float h = std::clamp(area.y + area.h, y, 1.0f) - y;
  if (w > 0.0f && h > 0.0f) nk_fill_rect(commands_, pixels({x, y, w, h}), radius * scale_, paint);
}

void world_ui_canvas::stroke(const ui_rect area, const nk_color paint, const float weight, const float radius) const {
  nk_stroke_rect(commands_, pixels(area), radius * scale_, weight * scale_, paint);
}

void world_ui_canvas::line(const glm::vec2 a, const glm::vec2 b, const nk_color paint, const float weight) const {
  nk_stroke_line(commands_, origin_x_ + a.x * size_.x, a.y * size_.y, origin_x_ + b.x * size_.x, b.y * size_.y,
                 weight * scale_, paint);
}

void world_ui_canvas::disc(const glm::vec2 centre, const float radius, const nk_color paint) const {
  const float radius_px = radius * scale_;
  const float x = radius_px / size_.x;
  const float y = radius_px / size_.y;
  nk_fill_circle(commands_, pixels({centre.x - x, centre.y - y, x * 2, y * 2}), paint);
}

void world_ui_canvas::text(const ui_rect area, const std::string_view value, const float preferred,
                           const nk_color paint, const text_align where, const float padding,
                           const uint32_t face) const {
  text_in(pixels(area), value, font_px(preferred), paint, where, padding * scale_, face);
}

void world_ui_canvas::text_in(struct nk_rect cell, const std::string_view value, const int preferred_px,
                              const nk_color paint, const text_align where, const float padding_px,
                              const uint32_t face) const {
  if (value.empty()) return;
  cell.x += padding_px;
  cell.w -= 2 * padding_px;
  if (cell.w <= 2 || cell.h <= 4) return;
  const auto& base = batch_->font(std::clamp(preferred_px, 1, batch_->max_font_px()), face);
  const int count = int(value.size());
  const float width_at_base = base.width(base.userdata, base.height, value.data(), count);
  // Запас под выносы глифов и целочисленные координаты команд Nuklear.
  const float scale = std::min({1.0f, (cell.h - 3) / base.height, (cell.w - 2) / std::max(1.0f, width_at_base)});
  const auto& font = batch_->font(std::max(1, int(base.height * scale)), face);
  const float text_width = font.width(font.userdata, font.height, value.data(), count);
  if (where == text_align::centre) cell.x += std::max(0.0f, (cell.w - text_width) * .5f);
  if (where == text_align::right) cell.x += std::max(0.0f, cell.w - text_width - 2);
  cell.w = std::ceil(text_width) + 1;
  cell.y += cell.h * .5f - font.height * batch_->cap_centre(face);
  cell.h = font.height;
  nk_draw_text(commands_, cell, value.data(), count, &font, nk_rgba(0, 0, 0, 0), paint);
}

float world_ui_canvas::text_width(const std::string_view value, const float size, const uint32_t face) const {
  if (value.empty()) return 0.0f;
  const auto& font = batch_->font(std::clamp(font_px(size), 1, batch_->max_font_px()), face);
  return font.width(font.userdata, font.height, value.data(), int(value.size())) / scale_;
}

void world_ui_canvas::image(const ui_rect area, const uint32_t texture_id, const nk_color tint) const {
  const auto picture = nk_image_id(int(texture_id));
  nk_draw_image(commands_, pixels(area), &picture, tint);
}

world_ui_batch::world_ui_batch(const nk_user_font& font, const world_ui_options options)
  : state_(std::make_unique<impl>(std::span<const world_ui_face>({world_ui_face{&font, options.cap_centre}}), options)) {}

world_ui_batch::world_ui_batch(const std::span<const world_ui_face> faces, const world_ui_options options)
  : state_(std::make_unique<impl>(faces, options)) {}

world_ui_batch::~world_ui_batch() noexcept = default;
world_ui_batch::world_ui_batch(world_ui_batch&&) noexcept = default;
world_ui_batch& world_ui_batch::operator=(world_ui_batch&&) noexcept = default;

namespace {

// Один ввод Nuklear на кадр. at — в координатах контекста; без указателя мышь уходит далеко за все окна, и
// прошлое нажатие отпускается там же.
void feed_input(nk_context& context, const glm::vec2 at, const bool left, const bool right) {
  const int x = int(std::floor(at.x)), y = int(std::floor(at.y));
  nk_input_begin(&context);
  nk_input_motion(&context, x, y);
  nk_input_button(&context, NK_BUTTON_LEFT, x, y, left);
  nk_input_button(&context, NK_BUTTON_RIGHT, x, y, right);
  nk_input_end(&context);
  // API ввода Nuklear целочисленный, а пиксель панели в мире — заметная доля её кнопки (панель меньше экрана,
  // указатель приходит из долей поверхности). Позиция и место нажатия кладутся без округления.
  auto& mouse = context.input.mouse;
  mouse.pos = nk_vec2(at.x, at.y);
  mouse.delta = nk_vec2(at.x - mouse.prev.x, at.y - mouse.prev.y);
  for (const auto button : {NK_BUTTON_LEFT, NK_BUTTON_RIGHT}) {
    if (mouse.buttons[button].clicked != 0) mouse.buttons[button].clicked_pos = mouse.pos;
  }
}

const glm::vec2 nowhere{-100000.0f};

} // namespace

void world_ui_batch::begin(const std::optional<world_ui_pointer>& pointer) {
  auto& out = *state_;
  if (out.open) utils::error{}("visage world UI: begin() inside an open window");
  out.origins.clear();
  out.vertices.clear();
  out.indices.clear();
  out.commands.clear();
  out.transforms.clear();
  out.next_x = 0.0f;
  // Кадр без convert (панели, нарисованные без экрана) сбрасывается здесь, иначе команды копились бы.
  if (!out.converted) nk_clear(&out.context);
  out.converted = false;
  // Прошлый кадр получил указатель, но интерактивного окна в нём не было: кнопки отпускаются за окнами.
  if (!out.fed) feed_input(out.context, nowhere, false, false);
  // Указатель получит окно, открытое с interactive = true: его место в контексте известно только тогда.
  out.pointer = pointer;
  out.fed = !pointer.has_value();
  if (!pointer) feed_input(out.context, nowhere, false, false);
}

std::optional<world_ui_canvas> world_ui_batch::begin_window(const std::string_view name, const glm::vec2 size_px,
                                                            const world_ui_transform& placement, const bool interactive) {
  auto& out = *state_;
  if (out.open) utils::error{}("visage world UI: window '{}' opened inside another window", name);
  if (interactive && (!out.pointer || out.fed))
    utils::error{}("visage world UI: window '{}' wants the pointer, but {}", name,
                   out.pointer ? "another window of the frame has received it" : "begin() got no pointer");
  if (!(size_px.x > 0.0f) || !(size_px.y > 0.0f))
    utils::error{}("visage world UI: window '{}' has size {}x{} px", name, size_px.x, size_px.y);
  nk_handle owner{};
  owner.id = int(out.origins.size());
  out.origins.push_back({out.next_x, size_px.x});
  out.transforms.push_back(placement);
  out.open = true;
  out.name.assign(name);
  const float x = out.next_x;
  out.next_x += size_px.x + 16.0f;
  if (interactive) {
    // Пиксели окна -> координаты контекста: окна кадра стоят в ряд по x.
    feed_input(out.context, out.pointer->position + glm::vec2(x, 0.0f), out.pointer->left, out.pointer->right);
    out.fed = true;
  }
  // nk_set_user_data меняет ctx->current, который после nk_end ещё указывает на прошлое окно.
  // Значение в контексте nk_begin скопирует в буфер команд нового окна.
  out.context.userdata = owner;
  if (!nk_begin(&out.context, out.name.c_str(), nk_rect(x, 0.0f, size_px.x, size_px.y),
                interactive ? nk_flags(NK_WINDOW_NO_SCROLLBAR) : nk_flags(NK_WINDOW_NO_INPUT | NK_WINDOW_NO_SCROLLBAR)))
    return std::nullopt;
  // Теперь current — это окно: каждая следующая команда получает его userdata.
  nk_set_user_data(&out.context, owner);
  const float scale = out.options.reference_height > 0.0f ? size_px.y / out.options.reference_height : 1.0f;
  std::optional<glm::dvec2> pointer;
  if (interactive) {
    const auto& mouse = out.context.input.mouse.pos;
    pointer = (glm::dvec2(mouse.x, mouse.y) - glm::dvec2(x, 0.0)) / glm::dvec2(size_px);
  }
  return world_ui_canvas(nk_window_get_canvas(&out.context), *this, x, size_px, scale, pointer);
}

void world_ui_batch::end_window() {
  auto& out = *state_;
  if (!out.open) utils::error{}("visage world UI: end_window() without an open window");
  nk_end(&out.context);
  out.open = false;
}

void world_ui_batch::convert(const uint32_t viewport_width, const uint32_t viewport_height) {
  auto& out = *state_;
  if (out.open) utils::error{}("visage world UI: convert() inside window '{}'", out.name);
  static const nk_draw_vertex_layout_element layout[] = {
    {NK_VERTEX_POSITION, NK_FORMAT_FLOAT, offsetof(gui_vertex_t, pos)},
    {NK_VERTEX_TEXCOORD, NK_FORMAT_FLOAT, offsetof(gui_vertex_t, uv)},
    {NK_VERTEX_COLOR, NK_FORMAT_R8G8B8A8, offsetof(gui_vertex_t, color)},
    {NK_VERTEX_LAYOUT_END}};
  nk_convert_config config{};
  config.vertex_layout = layout;
  config.vertex_size = sizeof(gui_vertex_t);
  config.vertex_alignment = alignof(gui_vertex_t);
  config.tex_null = nk_draw_null_texture{nk_handle{}, nk_vec2(0, 0)};
  config.circle_segment_count = config.curve_segment_count = config.arc_segment_count = 16;
  config.global_alpha = 1.0f;
  config.shape_AA = config.line_AA = out.options.anti_aliasing ? NK_ANTI_ALIASING_ON : NK_ANTI_ALIASING_OFF;
  nk_buffer_clear(&out.draw_commands);
  nk_buffer_clear(&out.vertex_data);
  nk_buffer_clear(&out.index_data);
  const auto converted = nk_convert(&out.context, &out.draw_commands, &out.vertex_data, &out.index_data, &config);
  if (converted != NK_CONVERT_SUCCESS)
    utils::error{}("visage world UI: nk_convert of {} windows failed with flags {}", out.origins.size(), converted);

  constexpr uint32_t unassigned = std::numeric_limits<uint32_t>::max();
  const auto* source = static_cast<const gui_vertex_t*>(out.vertex_data.memory.ptr);
  const auto* indices = static_cast<const gui_index_t*>(out.index_data.memory.ptr);
  const size_t vertex_count = out.vertex_data.allocated / sizeof(gui_vertex_t);
  const size_t index_count = out.index_data.allocated / sizeof(gui_index_t);
  if (vertex_count > size_t(std::numeric_limits<gui_index_t>::max()) + 1)
    utils::error{}("visage world UI: {} vertices exceed the 16-bit index range", vertex_count);
  out.vertices.assign(vertex_count, world_ui_vertex{{0, 0}, {0, 0}, 0, unassigned});
  out.indices.assign(indices, indices + index_count);
  size_t first = 0;
  const nk_draw_command* command = nullptr;
  nk_draw_foreach(command, &out.context, &out.draw_commands) {
    if (command->elem_count == 0) continue;
    const auto owner = uint32_t(command->userdata.id);
    const size_t end = first + command->elem_count;
    if (owner >= out.origins.size() || end > index_count)
      utils::error{}("visage world UI: command of window {} of {}, index end {} of {}", owner, out.origins.size(), end,
                     index_count);
    const auto origin = out.origins[owner];
    for (; first < end; ++first) {
      const auto index = indices[first];
      if (index >= vertex_count) utils::error{}("visage world UI: index {} exceeds {} vertices", index, vertex_count);
      auto& vertex = out.vertices[index];
      if (vertex.window == owner) continue;
      if (vertex.window != unassigned)
        utils::error{}("visage world UI: vertex {} belongs to windows {} and {}", index, vertex.window, owner);
      const auto& from = source[index];
      vertex = {{from.pos[0] - origin.x, from.pos[1]}, {from.uv[0], from.uv[1]}, from.color, owner};
    }
    gui_draw_command_t draw{};
    draw.elem_count = command->elem_count;
    draw.clip_w = float(viewport_width);
    draw.clip_h = float(viewport_height);
    draw.texture_id = uint32_t(command->texture.id);
    out.commands.push_back(draw);
  }
  nk_clear(&out.context);
  out.converted = true;
}

nk_context& world_ui_batch::context() noexcept { return state_->context; }
const nk_context& world_ui_batch::context() const noexcept { return state_->context; }

const nk_user_font& world_ui_batch::font(const int px, const uint32_t face) const {
  if (px < 1 || px > state_->options.max_font_px)
    utils::error{}("visage world UI: font size {} px is outside 1..{}", px, state_->options.max_font_px);
  if (face >= state_->cap_centres.size())
    utils::error{}("visage world UI: font {} is outside {} fonts", face, state_->cap_centres.size());
  return state_->fonts[face * state_->stride + size_t(px)];
}

int world_ui_batch::max_font_px() const noexcept { return state_->options.max_font_px; }

float world_ui_batch::cap_centre(const uint32_t face) const {
  if (face >= state_->cap_centres.size())
    utils::error{}("visage world UI: font {} is outside {} fonts", face, state_->cap_centres.size());
  return state_->cap_centres[face];
}

uint32_t world_ui_batch::face_count() const noexcept { return uint32_t(state_->cap_centres.size()); }
size_t world_ui_batch::window_count() const noexcept { return state_->origins.size(); }

std::span<const world_ui_vertex> world_ui_batch::vertices() const noexcept { return state_->vertices; }
std::span<const gui_index_t> world_ui_batch::indices() const noexcept { return state_->indices; }
std::span<const gui_draw_command_t> world_ui_batch::commands() const noexcept { return state_->commands; }
std::span<const world_ui_transform> world_ui_batch::transforms() const noexcept { return state_->transforms; }

} // namespace visage
} // namespace devils_engine
