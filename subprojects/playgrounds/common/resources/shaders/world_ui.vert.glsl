#version 450
#include <utils/shared.h>

// Алгоритм: visage::world_ui_batch выдаёт один поток вершин Nuklear для N окон. Позиция вершины —
// локальные пиксели её окна, window — номер записи world_ui_transform. Запись ставит окно на
// поверхность в мире, в прямоугольник вьюпорта или над якорем; формулу считает
// world_ui_clip_position из utils/shared.h, та же функция даёт CPU прямоугольник окна для выбора.
// Камера: первым членом uniform-блока должна идти view_projection.

layout(location = 0) in vec2 in_position;
layout(location = 1) in vec2 in_uv;
layout(location = 2) in vec4 in_color;
layout(location = 3) in uint in_window;

layout(set = 0, binding = 0, std140) uniform Camera {
  mat4 view_projection;
} camera;

layout(set = 1, binding = 0, std430) readonly buffer WorldUiTransforms {
  world_ui_transform windows[];
} world_ui;

layout(location = 0) out vec2 out_uv;
layout(location = 1) out vec4 out_color;
layout(location = 2) out float out_fade;

void main() {
  float fade = 1.0;
  gl_Position = world_ui_clip_position(world_ui.windows[in_window], in_position, camera.view_projection, fade);
  out_uv = in_uv;
  out_color = in_color;
  out_fade = fade;
}
