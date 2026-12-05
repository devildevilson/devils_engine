#ifndef DEVILS_ENGINE_UTILS_WORLD_SURFACE_H
#define DEVILS_ENGINE_UTILS_WORLD_SURFACE_H

#include <optional>

#include <glm/geometric.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

namespace devils_engine {
namespace utils {

// Плоский прямоугольник в мире: экран поста, табличка, стекло прибора. Точка uv лежит в
// top_left + across * u + down * v, u и v от 0 до 1; v растёт вниз, как у экранных координат.
// Лицевая сторона смотрит по normalize(cross(down, across)); с обратной стороны луч не попадает.
// Модель выбирает пост лучом взгляда, отрисовка кладёт на ту же поверхность окно интерфейса.
struct world_surface {
  struct hit_t {
    float distance; // в единицах длины direction
    glm::vec2 uv;
  };

  glm::vec3 top_left{0.0f};
  glm::vec3 across{0.0f};
  glm::vec3 down{0.0f};

  glm::vec3 point(const glm::vec2 uv) const { return top_left + across * uv.x + down * uv.y; }
  glm::vec3 normal() const { return glm::normalize(glm::cross(down, across)); }

  // Луч из eye по direction. Скользящий луч (|cos| <= 0.001 к лицевой стороне), луч с обратной
  // стороны и точка за краем дают nullopt.
  std::optional<hit_t> hit(const glm::vec3 eye, const glm::vec3 direction) const {
    const auto outward = normal();
    const float incidence = glm::dot(outward, direction);
    if (incidence >= -.001f) return std::nullopt;
    const float distance = glm::dot(top_left - eye, outward) / incidence;
    if (distance <= 0.0f) return std::nullopt;
    const auto from_corner = eye + direction * distance - top_left;
    const glm::vec2 uv{glm::dot(from_corner, across) / glm::dot(across, across),
                       glm::dot(from_corner, down) / glm::dot(down, down)};
    if (uv.x < 0.0f || uv.x > 1.0f || uv.y < 0.0f || uv.y > 1.0f) return std::nullopt;
    return hit_t{distance, uv};
  }
};

} // namespace utils
} // namespace devils_engine

#endif
