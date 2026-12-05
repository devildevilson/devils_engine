// Окна интерфейса в мире (visage/world_ui.h, utils/world_surface.h, world_ui_clip_position из
// utils/shared.h) без Vulkan. Формулы размещения сверяются с прежними шейдерами потребителей:
// закреплённая поверхность и полноэкранный пульт подлодки (deck_ui.vert до 2026-12-05) и окно над
// якорем PF05 (world_ui.vert до 2026-12-05). Пакет проверяется на одном nk_convert для нескольких
// окон: номер окна в каждой вершине, локальные пиксели, вписывание текста в ячейку.

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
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
