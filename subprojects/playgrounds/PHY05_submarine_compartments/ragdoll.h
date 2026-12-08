#pragma once

#include <Jolt/Jolt.h>

#include <array>
#include <cstddef>

#include "devils_engine/kinesis/prototype_doll.h"

namespace devils_engine::phy05 {

// Кукла — прототипная кукла kinesis: 11 тел, 10 суставов, 70 кг. Своё у PHY05 — только
// плотности звеньев для воды.
using limb = kinesis::prototype_doll::part;
inline constexpr size_t limb_count = kinesis::prototype_doll::part_count;
using limb_form = kinesis::prototype_doll::form;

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

}
