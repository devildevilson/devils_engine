#pragma once

// Переходник с Jolt: переводы типов границы kinesis (GLM, свои номера тел и флаги шага) в типы
// Jolt и обратно. Копируют значения без арифметики: перевод туда и обратно бит в бит тот же.
// Подключает Jolt, потребитель линкует Jolt::Jolt сам.

#include <glm/gtc/quaternion.hpp>
#include <glm/vec3.hpp>

#include <Jolt/Jolt.h>
#include <Jolt/Physics/Body/BodyID.h>
#include <Jolt/Physics/Body/MotionType.h>
#include <Jolt/Physics/EPhysicsUpdateError.h>

#include "devils_engine/kinesis/bodies.h"
#include "devils_engine/kinesis/world.h"

namespace devils_engine::kinesis::jolt {

inline JPH::Vec3 to_jolt(const glm::vec3& value) noexcept { return JPH::Vec3(value.x, value.y, value.z); }
inline JPH::Quat to_jolt(const glm::quat& value) noexcept { return JPH::Quat(value.x, value.y, value.z, value.w); }
inline JPH::BodyID to_jolt(const body_id value) noexcept { return JPH::BodyID(value.value); }
inline JPH::EMotionType to_jolt(const motion value) noexcept { return JPH::EMotionType(value); }

inline glm::vec3 to_glm(const JPH::Vec3 value) noexcept { return {value.GetX(), value.GetY(), value.GetZ()}; }
inline glm::quat to_glm(const JPH::Quat value) noexcept {
  return glm::quat::wxyz(value.GetW(), value.GetX(), value.GetY(), value.GetZ());
}

inline body_id to_kinesis(const JPH::BodyID value) noexcept { return {value.GetIndexAndSequenceNumber()}; }
inline step_error to_kinesis(const JPH::EPhysicsUpdateError value) noexcept { return step_error(uint32_t(value)); }

}
