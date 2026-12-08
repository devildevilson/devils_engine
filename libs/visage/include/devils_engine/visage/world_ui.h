#ifndef DEVILS_ENGINE_VISAGE_WORLD_UI_H
#define DEVILS_ENGINE_VISAGE_WORLD_UI_H

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>

#include <glm/mat4x4.hpp>
#include <glm/vec2.hpp>
#include <glm/ext/vector_double2.hpp>
#include <glm/vec3.hpp>

#include "devils_engine/utils/shared.h"
#include "devils_engine/utils/world_surface.h"
#include "devils_engine/visage/header.h"
#include "devils_engine/visage/render_output.h"

// Окна интерфейса в мире: экраны постов, подписи над объектами, полноэкранные пульты.
// Каждый кадр C++ открывает N окон в одном собственном nk_context (Lua в этом пути не участвует),
// затем ОДИН nk_convert выдаёт общий поток вершин. Вершина несёт номер окна, запись окна
// (utils::shared::world_ui_transform) говорит шейдеру, куда окно поставить. Матрица не размножает
// draw calls: отдельные команды появляются только там, где Nuklear меняет текстуру.
// Шейдер вершин: world_ui_clip_position из utils/shared.h; ресурсы painter задаёт потребитель.

namespace devils_engine {
namespace visage {

using world_ui_transform = utils::shared::world_ui_transform;
static_assert(sizeof(world_ui_transform) == 64);

// gui_vertex_t плюс номер окна. Позиция — локальные пиксели окна от левого верхнего угла.
struct world_ui_vertex {
  float pos[2];
  float uv[2];
  uint32_t color;
  uint32_t window;
};
static_assert(sizeof(world_ui_vertex) == 24);

// Окно над точкой мира. pixel_offset — левый верхний угол окна относительно проекции якоря при
// масштабе 1. Масштаб reference_distance / depth зажат в [min_scale, max_scale]; окно гаснет
// от fade_start к fade_end.
struct world_anchor {
  glm::vec3 position{0.0f};
  glm::vec2 pixel_offset{0.0f};
  float reference_distance = 5.5f;
  float min_scale = .45f;
  float max_scale = 1.35f;
  float fade_start = 13.0f;
  float fade_end = 16.0f;
};

world_ui_transform place_on_surface(const utils::world_surface& surface, glm::vec2 size_px);
// clip_scale — половины прямоугольника в NDC; {1, 1} занимает весь вьюпорт.
world_ui_transform place_on_screen(glm::vec2 clip_scale, glm::vec2 size_px);
// Политика приводится к допустимой: положительные дистанции, max_scale >= min_scale, fade_end > fade_start.
world_ui_transform place_above(const world_anchor& anchor, glm::vec2 size_px, glm::vec2 viewport_px);

// Прямоугольник окна на экране в пикселях вьюпорта и глубина (clip.w) его левого верхнего угла.
// Считается той же функцией, что и вершина в шейдере. nullopt — окно скрыто или за камерой.
struct screen_rect {
  glm::vec2 min;
  glm::vec2 max;
  float depth;
};
std::optional<screen_rect> project_window(const world_ui_transform& window, const glm::mat4& view_projection,
                                          glm::vec2 viewport_px);

// Прямоугольник в долях окна: x и y от 0 до 1.
struct ui_rect {
  float x, y, w, h;
};

enum class text_align : uint8_t { left, centre, right };

class world_ui_batch;

// Примитивы в долях открытого окна. Действителен между begin_window и end_window. Для своих
// фигур есть commands() и pixels(): координаты Nuklear включают служебный сдвиг окна.
//
// Размеры в пикселях — радиус, толщина, кегль, отступ — заданы для окна высотой
// world_ui_options::reference_height и умножаются на scale(); без опорной высоты scale() = 1, и это
// пиксели окна. text_in — исключение: он целиком в пикселях контекста.
class world_ui_canvas {
public:
  struct nk_rect pixels(ui_rect area) const;
  glm::vec2 size() const noexcept { return size_; }
  // Высота окна к опорной высоте пакета; 1 без опорной высоты.
  float scale() const noexcept { return scale_; }
  // Указатель кадра в долях окна; только у окна, открытого с interactive = true. Считается в double от позиции
  // мыши контекста Nuklear (со сдвигом окна), как её видит nk.input.mouse_position.
  std::optional<glm::dvec2> pointer() const noexcept { return pointer_; }
  nk_command_buffer* commands() const noexcept { return commands_; }

  // Прямоугольник обрезается краями окна.
  void fill(ui_rect area, nk_color paint, float radius = 0.0f) const;
  void stroke(ui_rect area, nk_color paint, float weight = 1.0f, float radius = 0.0f) const;
  void line(glm::vec2 a, glm::vec2 b, nk_color paint, float weight = 2.0f) const;
  void disc(glm::vec2 centre, float radius, nk_color paint) const;
  // Текст вписывается в ячейку: кегль не больше preferred (после масштаба — округлённого до пикселя) и
  // уменьшается, пока строка не войдёт по ширине и высоте. Пиксельные размеры — из таблицы шрифта face пакета.
  void text(ui_rect area, std::string_view value, float preferred, nk_color paint,
            text_align where = text_align::left, float padding = 4.0f, uint32_t face = 0) const;
  // То же в пикселях контекста Nuklear (координаты commands(), со сдвигом окна), без масштаба.
  void text_in(struct nk_rect cell, std::string_view value, int preferred_px, nk_color paint,
               text_align where = text_align::left, float padding_px = 4.0f, uint32_t face = 0) const;
  // Ширина строки кеглем size шрифта face, без вписывания в ячейку; size и ответ — в масштабе холста.
  float text_width(std::string_view value, float size, uint32_t face = 0) const;
  // texture_id упакован tex_id::pack.
  void image(ui_rect area, uint32_t texture_id, nk_color tint = nk_rgb(255, 255, 255)) const;

private:
  friend class world_ui_batch;
  world_ui_canvas(nk_command_buffer* commands, const world_ui_batch& batch, float origin_x, glm::vec2 size, float scale,
                  std::optional<glm::dvec2> pointer);

  int font_px(float size) const;

  nk_command_buffer* commands_;
  const world_ui_batch* batch_;
  float origin_x_;
  glm::vec2 size_;
  float scale_;
  std::optional<glm::dvec2> pointer_;
};

// Один шрифт пакета. cap_centre — где по высоте ячейки центрировать заглавные буквы, в долях
// высоты шрифта от верха текстового прямоугольника Nuklear; зависит от атласа.
struct world_ui_face {
  const nk_user_font* font = nullptr;
  float cap_centre = .69f;
};

// cap_centre шрифта по глифу letter: Nuklear ставит глиф на y + offset.y текстового прямоугольника,
// так что середина заглавной — (offset.y + height / 2) / высота шрифта. Шрифт без query или без
// глифа letter — критическая ошибка.
float measure_cap_centre(const nk_user_font& font, nk_rune letter = 'H');

struct world_ui_options {
  // Таблица каждого шрифта: по nk_user_font на каждый целый размер 1..max_font_px.
  int max_font_px = 48;
  // Размер шрифта виджетов Nuklear по умолчанию; виджеты пишут шрифтом 0.
  int default_font_px = 18;
  // cap_centre единственного шрифта в конструкторе с одним nk_user_font.
  float cap_centre = .69f;
  // Опорная высота окна для пиксельных размеров холста (world_ui_canvas::scale); 0 — пиксели окна.
  float reference_height = 0.0f;
  bool anti_aliasing = true;
};

// Указатель оператора панели в пикселях её окна: позиция (дробная, без округления до пикселя) и зажатые
// кнопки в этом кадре.
struct world_ui_pointer {
  glm::vec2 position{0.0f};
  bool left = false;
  bool right = false;
};
// Кнопка указателя кадра: поле world_ui_pointer::left или right.
enum class world_ui_button : uint8_t { left, right };

class world_ui_batch {
public:
  // Шрифт копируется в таблицу размеров; его userdata и атлас должны жить дольше пакета.
  explicit world_ui_batch(const nk_user_font& font, world_ui_options options = {});
  // Несколько шрифтов: номер шрифта — его место в faces. Пустой список, шрифт без функции ширины
  // или cap_centre вне [0, 1] — критическая ошибка.
  world_ui_batch(std::span<const world_ui_face> faces, world_ui_options options);
  ~world_ui_batch() noexcept;
  world_ui_batch(world_ui_batch&&) noexcept;
  world_ui_batch& operator=(world_ui_batch&&) noexcept;
  world_ui_batch(const world_ui_batch&) = delete;
  world_ui_batch& operator=(const world_ui_batch&) = delete;

  // Начало кадра: очищает прошлый вывод и команды кадра, не прошедшего convert (рисование без экрана).
  // pointer — ввод оператора для окна, которое откроется с interactive = true; без указателя ввода нет ни
  // у одного окна.
  void begin(const std::optional<world_ui_pointer>& pointer = std::nullopt);
  // Окно получает номер window_count() до вызова. Имя должно быть уникальным в кадре. Между
  // begin_window и end_window можно рисовать через холст и вызывать виджеты context().
  // Пустой результат значит, что Nuklear не открыл окно; end_window всё равно обязателен.
  // interactive: окно получает указатель кадра (в пикселях окна); такое окно в кадре одно, и begin должен
  // был получить указатель, иначе utils::error. Остальные окна ввода не видят.
  std::optional<world_ui_canvas> begin_window(std::string_view name, glm::vec2 size_px,
                                              const world_ui_transform& placement, bool interactive = false);
  void end_window();
  // Один nk_convert для всех окон кадра. Ножницы команд — весь вьюпорт.
  void convert(uint32_t viewport_width, uint32_t viewport_height);

  nk_context& context() noexcept;
  const nk_context& context() const noexcept;
  const nk_user_font& font(int px, uint32_t face = 0) const;
  int max_font_px() const noexcept;
  float cap_centre(uint32_t face = 0) const;
  uint32_t face_count() const noexcept;
  size_t window_count() const noexcept;

  std::span<const world_ui_vertex> vertices() const noexcept;
  std::span<const gui_index_t> indices() const noexcept;
  std::span<const gui_draw_command_t> commands() const noexcept;
  std::span<const world_ui_transform> transforms() const noexcept;

private:
  struct impl;
  std::unique_ptr<impl> state_;
};

} // namespace visage
} // namespace devils_engine

#endif
