// Окна интерфейса в мире (visage/world_ui.h, utils/world_surface.h, world_ui_clip_position из
// utils/shared.h) без Vulkan. Формулы размещения сверяются с прежними шейдерами потребителей:
// закреплённая поверхность и полноэкранный пульт подлодки (deck_ui.vert до 2026-12-05) и окно над
// якорем PF05 (world_ui.vert до 2026-12-05). Пакет проверяется на одном nk_convert для нескольких
// окон: номер окна в каждой вершине, локальные пиксели, вписывание текста в ячейку.

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <span>
#include <string_view>

#include <glm/ext/matrix_clip_space.hpp>
#include <glm/ext/matrix_transform.hpp>

#include "devils_engine/visage/world_ui.h"

namespace {

using namespace devils_engine;
using utils::world_surface;

constexpr uint32_t font_texture = 3;

float fake_width(nk_handle, const float height, const char*, const int length) {
  return float(length) * height * .6f;
}

void fake_query(nk_handle, const float height, nk_user_font_glyph* glyph, nk_rune, nk_rune) {
  glyph->uv[0] = nk_vec2(0, 0);
  glyph->uv[1] = nk_vec2(1, 1);
  glyph->offset = nk_vec2(0, 0);
  glyph->width = height * .6f;
  glyph->height = height;
  glyph->xadvance = height * .6f;
}

nk_user_font fake_font() {
  nk_user_font font{};
  font.height = 16;
  font.width = &fake_width;
  font.query = &fake_query;
  font.texture.id = int(visage::tex_id::pack(visage::gui_draw_mode::msdf, font_texture));
  return font;
}

// Второй шрифт вдвое уже первого и лежит в другой текстуре.
constexpr uint32_t narrow_texture = 5;

float narrow_width(nk_handle, const float height, const char*, const int length) {
  return float(length) * height * .3f;
}

void narrow_query(nk_handle, const float height, nk_user_font_glyph* glyph, nk_rune, nk_rune) {
  glyph->uv[0] = nk_vec2(0, 0);
  glyph->uv[1] = nk_vec2(1, 1);
  glyph->offset = nk_vec2(0, 0);
  glyph->width = height * .3f;
  glyph->height = height;
  glyph->xadvance = height * .3f;
}

nk_user_font narrow_font() {
  nk_user_font font = fake_font();
  font.width = &narrow_width;
  font.query = &narrow_query;
  font.texture.id = int(visage::tex_id::pack(visage::gui_draw_mode::msdf, narrow_texture));
  return font;
}

struct text_box {
  float left = 1e9f, right = -1e9f, top = 1e9f, bottom = -1e9f;
};

// Рамка вершин текста, нарисованного из текстуры texture.
text_box text_extent(const visage::world_ui_batch& batch, const uint32_t texture) {
  text_box box;
  size_t first = 0;
  for (const auto& command : batch.commands()) {
    if (visage::tex_id::type_of(command.texture_id) == visage::gui_draw_mode::msdf &&
        visage::tex_id::index_of(command.texture_id) == texture) {
      for (size_t i = first; i < first + command.elem_count; ++i) {
        const auto& vertex = batch.vertices()[batch.indices()[i]];
        box.left = std::min(box.left, vertex.pos[0]);
        box.right = std::max(box.right, vertex.pos[0]);
        box.top = std::min(box.top, vertex.pos[1]);
        box.bottom = std::max(box.bottom, vertex.pos[1]);
      }
    }
    first += command.elem_count;
  }
  return box;
}

bool near(const glm::vec4 a, const glm::vec4 b, const float tolerance = 1e-5f) {
  return glm::all(glm::lessThanEqual(glm::abs(a - b), glm::vec4(tolerance)));
}

glm::vec4 clip(const visage::world_ui_transform& window, const glm::vec2 local, const glm::mat4& vp, float& fade) {
  return utils::shared::world_ui_clip_position(window, local, vp, fade);
}

} // namespace

TEST_CASE("world surface hit returns distance and uv only from the front") {
  const world_surface face{{0, 2, 0}, {2, 0, 0}, {0, -1, 0}}; // лицом к +Z
  CHECK(face.normal().z == doctest::Approx(1));
  const auto hit = face.hit({1.5f, 1.25f, 3}, {0, 0, -1});
  REQUIRE(hit);
  CHECK(hit->distance == doctest::Approx(3));
  CHECK(hit->uv.x == doctest::Approx(.75f));
  CHECK(hit->uv.y == doctest::Approx(.75f));
  CHECK(glm::distance(face.point(hit->uv), glm::vec3(1.5f, 1.25f, 0)) < 1e-6f);
  CHECK_FALSE(face.hit({1.5f, 1.25f, -3}, {0, 0, 1}));  // обратная сторона
  CHECK_FALSE(face.hit({2.5f, 1.25f, 3}, {0, 0, -1}));  // за краем
  CHECK_FALSE(face.hit({1.5f, 1.25f, 3}, {1, 0, 0}));   // скользящий луч
  CHECK_FALSE(face.hit({1.5f, 1.25f, -3}, {0, 0, -1})); // поверхность позади глаза
}

TEST_CASE("surface and screen placements match the former deck shader") {
  const glm::mat4 vp = glm::perspective(1.1f, 16.0f / 9.0f, .1f, 50.0f) *
                       glm::lookAt(glm::vec3(-3, 1.6f, .4f), glm::vec3(3, 1.4f, 0), glm::vec3(0, 1, 0));
  const world_surface face{{3.218f, 1.960f, -1.28f}, {0, 0, 2.27f}, {0, -.85f, 0}};
  const glm::vec2 size{641, 240};
  const auto placed = visage::place_on_surface(face, size);
  for (const glm::vec2 local : {glm::vec2(0), glm::vec2(320.5f, 17), size}) {
    float fade = 0;
    const auto uv = local / size;
    const auto expected = vp * glm::vec4(face.top_left + uv.x * face.across + uv.y * face.down, 1);
    CHECK(near(clip(placed, local, vp, fade), expected));
    CHECK(fade == 1);
  }

  const glm::vec2 scale{.62f, .88f};
  const auto screen = visage::place_on_screen(scale, size);
  for (const glm::vec2 local : {glm::vec2(0), glm::vec2(100, 200), size}) {
    float fade = 0;
    const auto ndc = (local / size * 2.0f - 1.0f) * scale;
    CHECK(near(clip(screen, local, vp, fade), glm::vec4(ndc, 1, 1)));
    CHECK(fade == 1);
  }
}

TEST_CASE("anchor placement matches the former PF05 shader and its hit rectangle") {
  const glm::mat4 view = glm::lookAt(glm::vec3(0, 2, 6), glm::vec3(0, .8f, 0), glm::vec3(0, 1, 0));
  const glm::mat4 vp = glm::perspective(.9f, 1280.0f / 720.0f, .05f, 100.0f) * view;
  const glm::vec2 viewport{1280, 720};
  const glm::vec2 size{196, 92};
  const visage::world_anchor anchor{.position = {1.2f, .9f, -.4f}, .pixel_offset = {-98, -104}};
  const auto placed = visage::place_above(anchor, size, viewport);

  const auto anchor_clip = vp * glm::vec4(anchor.position, 1);
  const float depth = -(view * glm::vec4(anchor.position, 1)).z;
  const float scale = std::clamp(anchor.reference_distance / depth, anchor.min_scale, anchor.max_scale);
  for (const glm::vec2 local : {glm::vec2(0), glm::vec2(40, 70), size}) {
    float fade = 0;
    const auto pixel = (local + anchor.pixel_offset) * scale;
    const auto offset = pixel / viewport * 2.0f * anchor_clip.w;
    CHECK(near(clip(placed, local, vp, fade), glm::vec4(glm::vec2(anchor_clip) + offset, anchor_clip.z, anchor_clip.w)));
    CHECK(fade == doctest::Approx(1));
  }

  const auto rect = visage::project_window(placed, vp, viewport);
  REQUIRE(rect);
  const auto anchor_screen = (glm::vec2(anchor_clip) / anchor_clip.w * .5f + .5f) * viewport;
  CHECK(glm::distance(rect->min, anchor_screen + anchor.pixel_offset * scale) < 1e-3f);
  CHECK(glm::distance(rect->max, anchor_screen + (anchor.pixel_offset + size) * scale) < 1e-3f);
  CHECK(rect->depth == doctest::Approx(depth));

  // За fade_end окно скрыто и не участвует в выборе.
  const auto far = visage::place_above({.position = {0, .8f, -20}}, size, viewport);
  float fade = 1;
  CHECK(clip(far, glm::vec2(0), vp, fade).x == 2);
  CHECK(fade == 0);
  CHECK_FALSE(visage::project_window(far, vp, viewport));
  // Позади камеры — тоже.
  CHECK_FALSE(visage::project_window(visage::place_above({.position = {0, 2, 9}}, size, viewport), vp, viewport));
}

TEST_CASE("one convert serves several windows with local pixels and window ids") {
  visage::world_ui_batch batch(fake_font(), {.max_font_px = 48, .default_font_px = 16});
  const world_surface face{{0, 2, 0}, {2, 0, 0}, {0, -1, 0}};
  const glm::vec2 first{480, 240};
  const glm::vec2 second{200, 120};
  const visage::ui_rect cell{.1f, .4f, .3f, .2f};
  constexpr std::string_view long_text = "A LINE MUCH LONGER THAN ITS CELL";
  for (int frame = 0; frame < 2; ++frame) { // второй кадр проверяет очистку begin()
    batch.begin();
    if (const auto canvas = batch.begin_window("first", first, visage::place_on_surface(face, first))) {
      canvas->fill({0, 0, 1, 1}, nk_rgb(20, 30, 40));
      canvas->text(cell, long_text, 48, nk_rgb(255, 255, 255));
    }
    batch.end_window();
    if (const auto canvas = batch.begin_window("second", second, visage::place_on_screen({1, 1}, second))) {
      canvas->fill({0, 0, 1, 1}, nk_rgb(60, 30, 40), 4);
      canvas->disc({.5f, .5f}, 20, nk_rgb(255, 200, 0));
    }
    batch.end_window();
    batch.convert(800, 600);
  }

  REQUIRE(batch.window_count() == 2);
  REQUIRE(batch.transforms().size() == 2);
  CHECK(utils::shared::world_ui_mode_of(batch.transforms()[1]) == utils::shared::world_ui_mode_screen);
  const auto vertices = batch.vertices();
  REQUIRE_FALSE(vertices.empty());
  bool saw[2] = {false, false};
  float text_left = 1e9f, text_right = -1e9f, text_top = 1e9f, text_bottom = -1e9f;
  size_t first_index = 0;
  for (const auto& command : batch.commands()) {
    CHECK(command.clip_w == 800);
    CHECK(command.clip_h == 600);
    const bool text = visage::tex_id::type_of(command.texture_id) == visage::gui_draw_mode::msdf;
    for (size_t i = first_index; i < first_index + command.elem_count; ++i) {
      const auto& vertex = vertices[batch.indices()[i]];
      REQUIRE(vertex.window < 2);
      saw[vertex.window] = true;
      const auto size = vertex.window == 0 ? first : second;
      // Сглаживание краёв выносит вершины не дальше пикселя за окно.
      CHECK(vertex.pos[0] >= -1.0f);
      CHECK(vertex.pos[0] <= size.x + 1.0f);
      CHECK(vertex.pos[1] >= -1.0f);
      CHECK(vertex.pos[1] <= size.y + 1.0f);
      if (text) {
        CHECK(vertex.window == 0);
        text_left = std::min(text_left, vertex.pos[0]);
        text_right = std::max(text_right, vertex.pos[0]);
        text_top = std::min(text_top, vertex.pos[1]);
        text_bottom = std::max(text_bottom, vertex.pos[1]);
      }
    }
    first_index += command.elem_count;
  }
  CHECK(first_index == batch.indices().size());
  CHECK(saw[0]);
  CHECK(saw[1]);
  // Строка в 48 px шириной ~920 px вписана в ячейку 144x48 px с отступом 4 px.
  REQUIRE(text_right > text_left);
  CHECK(text_left >= cell.x * first.x + 4 - .5f);
  CHECK(text_right <= (cell.x + cell.w) * first.x - 4 + .5f);
  CHECK(text_top >= cell.y * first.y - 1);
  CHECK(text_bottom <= (cell.y + cell.h) * first.y + 1);
}

// Указатель кадра видит одно интерактивное окно на любом месте кадра; позиция дробная (пиксель панели в мире крупный),
// нажатие приходит один раз, а кадр без convert (рисование без экрана) не копит команды Nuklear.
TEST_CASE("the pointer reaches the interactive window with sub-pixel position and one press") {
  visage::world_ui_batch batch(fake_font(), {.max_font_px = 48, .default_font_px = 16});
  const world_surface face{{0, 2, 0}, {2, 0, 0}, {0, -1, 0}};
  const glm::vec2 size{240, 120};
  // Кнопка от 10.5 до 20.5 px: указатель на 10.75 внутри, хотя целая часть 10 — снаружи.
  const struct nk_rect button = nk_rect(10.5f, 10.5f, 10.0f, 10.0f);
  const auto frame = [&](const std::optional<visage::world_ui_pointer> pointer, const bool convert) {
    batch.begin(pointer);
    // Окно перед интерактивным сдвигает его по x контекста.
    if (const auto canvas = batch.begin_window("backdrop", size, visage::place_on_screen({1, 1}, size)))
      canvas->fill({0, 0, 1, 1}, nk_rgb(0, 0, 0));
    batch.end_window();
    bool pressed = false;
    if (const auto canvas = batch.begin_window("panel", size, visage::place_on_surface(face, size), pointer.has_value())) {
      canvas->fill({0, 0, 1, 1}, nk_rgb(20, 30, 40));
      const auto& input = batch.context().input;
      const auto bounds = nk_window_get_bounds(&batch.context());
      const struct nk_rect at = nk_rect(bounds.x + button.x, bounds.y + button.y, button.w, button.h);
      pressed = nk_input_is_mouse_pressed(&input, NK_BUTTON_LEFT) &&
                nk_input_has_mouse_click_down_in_rect(&input, NK_BUTTON_LEFT, at, nk_true);
    }
    batch.end_window();
    if (convert) batch.convert(800, 600);
    return pressed;
  };
  const visage::world_ui_pointer up{{10.75f, 15.0f}, false, false};
  const visage::world_ui_pointer down{{10.75f, 15.0f}, true, false};
  CHECK_FALSE(frame(up, true));
  CHECK(frame(down, true));
  CHECK_FALSE(frame(down, false)); // удержание — не новое нажатие
  CHECK_FALSE(frame(up, false));
  CHECK(frame(down, false));
  CHECK_FALSE(frame(visage::world_ui_pointer{{10.25f, 15.0f}, false, false}, false));
  CHECK_FALSE(frame(visage::world_ui_pointer{{10.25f, 15.0f}, true, false}, false)); // мимо кнопки на четверть пикселя
  // Кадры без convert не копят память команд Nuklear (её освобождает nk_clear).
  frame(up, false);
  frame(up, false);
  const auto used = batch.context().memory.allocated;
  for (int i = 0; i < 50; ++i) frame(up, false);
  CHECK(batch.context().memory.allocated == used);
  // Интерактивное окно в кадре одно, и только с указателем.
  batch.begin(std::nullopt);
  CHECK_THROWS(batch.begin_window("panel", size, visage::place_on_surface(face, size), true));
  batch.begin(up);
  batch.begin_window("panel", size, visage::place_on_surface(face, size), true);
  batch.end_window();
  CHECK_THROWS(batch.begin_window("second", size, visage::place_on_surface(face, size), true));
}

TEST_CASE("each font of the batch keeps its own size table, texture and cap centre") {
  const auto wide = fake_font();
  const auto narrow = narrow_font();
  const std::array faces{visage::world_ui_face{&wide, .69f}, visage::world_ui_face{&narrow, .25f}};
  visage::world_ui_batch batch(faces, {.max_font_px = 48, .default_font_px = 16});
  REQUIRE(batch.face_count() == 2);
  CHECK(batch.font(20, 1).height == 20);
  CHECK(batch.font(20, 1).width == &narrow_width);
  CHECK(batch.font(20, 0).width == &fake_width);
  CHECK(batch.cap_centre(1) == .25f);

  const glm::vec2 size{400, 200};
  const visage::ui_rect cell{0, .25f, 1, .5f}; // 400x100 px: строка входит обоими шрифтами в 40 px.
  batch.begin();
  if (const auto canvas = batch.begin_window("widths", size, visage::place_on_screen({1, 1}, size))) {
    CHECK(canvas->text_width("ABCDEFGHIJ", 40, 0) == doctest::Approx(240));
    CHECK(canvas->text_width("ABCDEFGHIJ", 40, 1) == doctest::Approx(120));
    CHECK(canvas->text_width("", 40, 1) == 0);
  }
  batch.end_window();
  batch.convert(800, 600);
  batch.begin();
  if (const auto canvas = batch.begin_window("faces", size, visage::place_on_screen({1, 1}, size))) {
    canvas->text(cell, "ABCDEFGHIJ", 40, nk_rgb(255, 255, 255), visage::text_align::left, 0, 0);
    canvas->text(cell, "ABCDEFGHIJ", 40, nk_rgb(255, 255, 255), visage::text_align::left, 0, 1);
  }
  batch.end_window();
  batch.convert(800, 600);

  const auto a = text_extent(batch, font_texture);
  const auto b = text_extent(batch, narrow_texture);
  REQUIRE(a.right > a.left);
  REQUIRE(b.right > b.left);
  // Десять глифов по .6 и по .3 высоты: 240 и 120 px.
  CHECK(std::abs((a.right - a.left) - 240) < 2);
  CHECK(std::abs((b.right - b.left) - 120) < 2);
  // Верх строки — центр ячейки минус cap_centre высоты шрифта.
  CHECK(std::abs(a.top - (100 - 40 * .69f)) < 1.5f);
  CHECK(std::abs(b.top - (100 - 40 * .25f)) < 1.5f);

  CHECK_THROWS(batch.font(20, 2));
  CHECK_THROWS(batch.cap_centre(2));
  const std::array missing{visage::world_ui_face{nullptr, .5f}};
  CHECK_THROWS(visage::world_ui_batch(missing, {}));
  const std::array outside{visage::world_ui_face{&wide, 1.5f}};
  CHECK_THROWS(visage::world_ui_batch(outside, {}));
  CHECK_THROWS(visage::world_ui_batch(std::span<const visage::world_ui_face>{}, {}));
}

TEST_CASE("cap centre is measured from the glyph box") {
  // Поддельный глиф начинается у верха строки и занимает всю высоту.
  CHECK(visage::measure_cap_centre(fake_font()) == doctest::Approx(.5f));
  nk_user_font blank = fake_font();
  blank.query = nullptr;
  CHECK_THROWS(visage::measure_cap_centre(blank));
}
