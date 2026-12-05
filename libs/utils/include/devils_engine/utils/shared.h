#ifndef DEVILS_ENGINE_UTILS_SHARED_H
#define DEVILS_ENGINE_UTILS_SHARED_H

#ifdef __cplusplus

#  include <cstddef>
#  include <cstdint>

#  include <glm/glm.hpp>

#  define INLINE inline
#  define INOUT(type) type&

namespace devils_engine {
namespace utils {
namespace shared {
using uint = uint32_t;
using vec4 = glm::vec4;
using vec3 = glm::vec3;
using vec2 = glm::vec2;
using mat4 = glm::mat4;

using glm::abs;
using glm::clamp;
using glm::dot;
using glm::floatBitsToUint;
using glm::max;
using glm::min;
using glm::packUnorm4x8;
using glm::smoothstep;
using glm::uintBitsToFloat;
using glm::unpackUnorm4x8;

#else

#  define INLINE
#  define INOUT(type) inout type

#endif

#define DEVILS_ENGINE_GPU_UINT_MAX 0xffffffffu
#define DEVILS_ENGINE_GPU_INT_MAX 0x7fffffff

const uint invalid_gpu_index = DEVILS_ENGINE_GPU_UINT_MAX;

const uint ui_draw_solid = 0u;
const uint ui_draw_msdf = 1u;
const uint ui_draw_image = 2u;
const uint ui_draw_composite = 3u;
const uint ui_draw_cooldown = 4u;
const uint ui_draw_mix = 5u;

const uint tex_index_bits = 14u;
const uint tex_index_mask = (1u << tex_index_bits) - 1u;
const uint tex_mirror_u = 1u << 14u;
const uint tex_mirror_v = 1u << 15u;
const uint tex_type_shift = 16u;
const uint tex_type_mask = 0xFu;
const uint tex_sampler_shift = 20u;
const uint tex_sampler_mask = 0xFu;

const uint sampler_linear = 0u;
const uint sampler_nearest = 1u;

INLINE bool valid_gpu_index(const uint index) {
  return index != invalid_gpu_index;
}

INLINE uint tex_pack(const uint type, const uint index, const bool mirror_u, const bool mirror_v, const uint sampler_id) {
  return (index & tex_index_mask) | (mirror_u ? tex_mirror_u : 0u) | (mirror_v ? tex_mirror_v : 0u) | ((type & tex_type_mask) << tex_type_shift) | ((sampler_id & tex_sampler_mask) << tex_sampler_shift);
}

INLINE uint tex_index_of(const uint id) {
  return id & tex_index_mask;
}

INLINE uint tex_type_of(const uint id) {
  return (id >> tex_type_shift) & tex_type_mask;
}

INLINE uint tex_sampler_of(const uint id) {
  return (id >> tex_sampler_shift) & tex_sampler_mask;
}

INLINE bool tex_mirror_u_of(const uint id) {
  return (id & tex_mirror_u) != 0u;
}

INLINE bool tex_mirror_v_of(const uint id) {
  return (id & tex_mirror_v) != 0u;
}

struct color_t {
  uint container;

#ifdef __cplusplus
  color_t() : container(0) {}
  color_t(const uint container) : container(container) {}
#endif
};

INLINE color_t make_color(const float r, const float g, const float b, const float a) {
  return color_t(packUnorm4x8(vec4(r, g, b, a)));
}

INLINE color_t make_color(const vec4 col) {
  return color_t(packUnorm4x8(col));
}

INLINE vec4 get_color(const color_t col) {
  return unpackUnorm4x8(col.container);
}

INLINE float median3(const float r, const float g, const float b) {
  return max(min(r, g), min(max(r, g), b));
}

INLINE uint prng(const uint prev) {
  uint z = prev + 0x6D2B79F5u;
  z = (z ^ z >> 15) * (1u | z);
  z ^= z + (z ^ z >> 7) * (61u | z);
  return z ^ z >> 14;
}

INLINE uint rotl(const uint x, int k) {
  return (x << k) | (x >> (32 - k));
}

// по идее должно давать хорошие результаты для чисел не 0
INLINE uint prng2(const uint s0, const uint s1) {
  const uint s1_tmp = s1 ^ s0;
  const uint new_s0 = rotl(s0, 26) ^ s1_tmp ^ (s1_tmp << 9);
  return rotl(new_s0 * 0x9E3779BBu, 5) * 5u;
}

INLINE float prng_normalize(const uint state) {
  // float32 - 1 бит знак, 8 бит экспонента и 23 мантисса
  const uint float_mask = 0x7fu << 23;
  const uint float_val = float_mask | (state >> 9); // зачем двигать? первые несколько бит обладают плохой энтропией
  return uintBitsToFloat(float_val) - float(1.0);
}

// формула безье (2 порядок): vec = (1-t)*(1-t)*p1+2*(1-t)*t*p2+t*t*p3, где
// p1 - начало линии, p2 - контрольная точка, p3 - конец линии,
// t - переменная от 0 до 1 обозначающая участок линии безье
// нужно выбрать подходящую степень разбиения и нарисовать кривую
INLINE vec4 quadratic_bezier(const vec4 p1, const vec4 p2, const vec4 p3, const float t) {
  const float inv_t = float(1.0) - t;
  return inv_t * inv_t * p1 + float(2.0) * inv_t * t * p2 + t * t * p3;
}

// Первая производная нужна не только чтобы рисовать саму кривую: это стабильная касательная для
// ориентации текста, ribbon/particles и других объектов, распределённых вдоль quadratic Bézier.
INLINE vec4 quadratic_bezier_derivative(const vec4 p1, const vec4 p2, const vec4 p3, const float t) {
  return float(2.0) * (float(1.0) - t) * (p2 - p1) + float(2.0) * t * (p3 - p2);
}

// две контрольных точки, 0 <= t <= 1
INLINE vec4 cubic_bezier(const vec4 p1, const vec4 p2, const vec4 p3, const vec4 p4, const float t) {
  const float inv_t = float(1.0) - t;
  return inv_t * inv_t * inv_t * p1 + float(3.0) * inv_t * inv_t * t * p2 + float(3.0) * inv_t * t * t * p3 + t * t * t * p4;
}

INLINE vec4 cubic_bezier_derivative(const vec4 p1, const vec4 p2, const vec4 p3, const vec4 p4, const float t) {
  const float inv_t = float(1.0) - t;
  return float(3.0) * inv_t * inv_t * (p2 - p1) +
         float(6.0) * inv_t * t * (p3 - p2) +
         float(3.0) * t * t * (p4 - p3);
}

// Окна интерфейса в мире (visage/world_ui.h). Nuklear рисует окно в локальных пикселях от левого
// верхнего угла, вершина несёт номер окна, а запись окна говорит, куда это окно поставить:
//   surface — на поверхность в мире: экран поста, табличка;
//   screen  — в прямоугольник вьюпорта по центру: полноэкранный пульт;
//   anchor  — над точкой мира: подпись над объектом. Размер следует перспективе
//             reference_distance / depth, зажат в [min_scale, max_scale], после fade_start окно
//             гаснет к fade_end. Глубина берётся из clip.w, поэтому проекция должна быть
//             перспективной; окно сохраняет глубину якоря.
// Одна и та же функция считает вершину в шейдере и прямоугольник окна для выбора мышью на CPU.
const uint world_ui_mode_surface = 0u;
const uint world_ui_mode_screen = 1u;
const uint world_ui_mode_anchor = 2u;

struct world_ui_transform {
  vec4 origin_mode;  // xyz: левый верхний угол поверхности или якорь; w: режим
  vec4 across_width; // surface: across.xyz | screen: половины вьюпорта в NDC (xy) | anchor: смещение окна
                     // в пикселях при масштабе 1 (xy), fade_start, fade_end. w у surface и screen — ширина окна, px
  vec4 down_height;  // surface: down.xyz | anchor: reference_distance, min_scale, max_scale.
                     // w у surface и screen — высота окна, px
  vec4 viewport;     // anchor: размер вьюпорта (xy) и окна (zw) в пикселях
};

INLINE uint world_ui_mode_of(const world_ui_transform window) {
  return uint(window.origin_mode.w + float(0.5));
}

INLINE float world_ui_anchor_scale(const world_ui_transform window, const float depth) {
  return clamp(window.down_height.x / max(depth, float(0.0001)), window.down_height.y, window.down_height.z);
}

INLINE float world_ui_anchor_fade(const world_ui_transform window, const float depth) {
  return float(1.0) - smoothstep(window.across_width.z, window.across_width.w, depth);
}

// Clip-позиция вершины окна по её локальным пикселям. fade = 0 — окно скрыто, вершина вынесена за клип.
INLINE vec4 world_ui_clip_position(const world_ui_transform window, const vec2 local_px, const mat4 view_projection,
                                   INOUT(float) fade) {
  const uint mode = world_ui_mode_of(window);
  fade = float(1.0);
  if (mode == world_ui_mode_screen) {
    const vec2 size = vec2(window.across_width.w, window.down_height.w);
    const vec2 ndc = (local_px / size * float(2.0) - float(1.0)) * vec2(window.across_width.x, window.across_width.y);
    return vec4(ndc.x, ndc.y, float(1.0), float(1.0));
  }
  if (mode == world_ui_mode_anchor) {
    const vec4 anchor = view_projection * vec4(vec3(window.origin_mode), float(1.0));
    fade = anchor.w > float(0.0) ? world_ui_anchor_fade(window, anchor.w) : float(0.0);
    if (fade <= float(0.0)) return vec4(float(2.0), float(2.0), float(2.0), float(1.0));
    const vec2 pixel = (local_px + vec2(window.across_width.x, window.across_width.y)) *
                       world_ui_anchor_scale(window, anchor.w);
    const vec2 offset = pixel / vec2(window.viewport.x, window.viewport.y) * float(2.0) * anchor.w;
    return vec4(anchor.x + offset.x, anchor.y + offset.y, anchor.z, anchor.w);
  }
  const vec2 uv = local_px / vec2(window.across_width.w, window.down_height.w);
  const vec3 world = vec3(window.origin_mode) + uv.x * vec3(window.across_width) + uv.y * vec3(window.down_height);
  return view_projection * vec4(world, float(1.0));
}

#ifdef __cplusplus
}
}
}
#endif

#endif
