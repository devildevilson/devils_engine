#pragma once

#include <Jolt/Jolt.h>
#include <Jolt/Core/Reference.h>
#include <Jolt/Physics/Collision/ObjectLayer.h>

#include <array>
#include <cstddef>

namespace JPH {
class RagdollSettings;
}

namespace devils_engine::phy05 {

// Кукла — копия рецепта PHY03: 11 тел, 10 суставов, 70 кг. Общим механизмом станет, когда
// граница проверится на обоих потребителях.
enum class limb : size_t {
  pelvis, chest, head, left_arm, left_forearm, right_arm, right_forearm,
  left_thigh, left_shin, right_thigh, right_shin, count
};
inline constexpr size_t limb_count = size_t(limb::count);

enum class limb_form { box, sphere, capsule };
struct limb_shape {
  limb_form form;
  // Половины сторон коробки или (радиус, половина цилиндра, радиус).
  JPH::Vec3 size;
  float mass;
  // Плотность звена относительно воды: грудь с воздухом в лёгких легче, конечности тяжелее.
  float density;
};

struct limb_pose {
  JPH::Vec3 position = JPH::Vec3::sZero();
  JPH::Quat rotation = JPH::Quat::sIdentity();
};

const std::array<limb_shape, limb_count>& limb_shapes();
// Стоячая поза: стопы в `feet`, лицо по +X, повёрнутое на `yaw` вокруг вертикали.
std::array<limb_pose, limb_count> standing_pose(JPH::Vec3 feet, float yaw);
JPH::Ref<JPH::RagdollSettings> make_ragdoll(JPH::ObjectLayer layer);

}
