#ifndef DEVILS_ENGINE_UTILS_SERIAL_GLM_H
#define DEVILS_ENGINE_UTILS_SERIAL_GLM_H

#include <string_view>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include "serialization.h"

// Канонические адаптеры кодека для float-векторов glm. Имена ("glm.vec2f"...) входят в layout-хеш и
// fingerprint схем (снимки ECS, компонентные образы сети): менять их — менять байты и отпечатки у
// всех потребителей. Значение пишется покомпонентно (f32, у dvec3 — f64), без padding; кватернион —
// в порядке x, y, z, w.

namespace devils_engine::utils::serial {

template <>
struct adapter<glm::vec2> {
  static constexpr std::string_view name = "glm.vec2f";
  static void write(writer& w, const glm::vec2& v) {
    w.f32(v.x);
    w.f32(v.y);
  }
  static void read(reader& r, glm::vec2& v) {
    v.x = r.f32();
    v.y = r.f32();
  }
};

template <>
struct adapter<glm::vec3> {
  static constexpr std::string_view name = "glm.vec3f";
  static void write(writer& w, const glm::vec3& v) {
    w.f32(v.x);
    w.f32(v.y);
    w.f32(v.z);
  }
  static void read(reader& r, glm::vec3& v) {
    v.x = r.f32();
    v.y = r.f32();
    v.z = r.f32();
  }
};

template <>
struct adapter<glm::vec4> {
  static constexpr std::string_view name = "glm.vec4f";
  static void write(writer& w, const glm::vec4& v) {
    w.f32(v.x);
    w.f32(v.y);
    w.f32(v.z);
    w.f32(v.w);
  }
  static void read(reader& r, glm::vec4& v) {
    v.x = r.f32();
    v.y = r.f32();
    v.z = r.f32();
    v.w = r.f32();
  }
};

template <>
struct adapter<glm::dvec3> {
  static constexpr std::string_view name = "glm.vec3d";
  static void write(writer& w, const glm::dvec3& v) {
    w.f64(v.x);
    w.f64(v.y);
    w.f64(v.z);
  }
  static void read(reader& r, glm::dvec3& v) {
    v.x = r.f64();
    v.y = r.f64();
    v.z = r.f64();
  }
};

template <>
struct adapter<glm::quat> {
  static constexpr std::string_view name = "glm.quatf";
  static void write(writer& w, const glm::quat& q) {
    w.f32(q.x);
    w.f32(q.y);
    w.f32(q.z);
    w.f32(q.w);
  }
  static void read(reader& r, glm::quat& q) {
    q.x = r.f32();
    q.y = r.f32();
    q.z = r.f32();
    q.w = r.f32();
  }
};

} // namespace devils_engine::utils::serial

#endif
