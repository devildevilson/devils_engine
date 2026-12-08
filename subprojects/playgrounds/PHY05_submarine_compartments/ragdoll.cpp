#include "ragdoll.h"

#include "devils_engine/kinesis/jolt/convert.h"

namespace devils_engine::phy05 {
namespace {

namespace doll = kinesis::prototype_doll;
using kinesis::jolt::to_glm;
using kinesis::jolt::to_jolt;

// Плотности дают телу 71,5 л на 70 кг: на воде оно едва держится, грудью вверх.
constexpr std::array<float, limb_count> densities{1.0f, .85f, 1.05f, 1.05f, 1.05f, 1.05f, 1.05f, 1.05f, 1.05f, 1.05f, 1.05f};

std::array<limb_shape, limb_count> make_shapes() {
  std::array<limb_shape, limb_count> result;
  for (size_t i = 0; i < limb_count; ++i) {
    const auto& shape = doll::shapes()[i];
    result[i] = {shape.kind, to_jolt(shape.size), shape.mass, densities[i]};
  }
  return result;
}

}

const std::array<limb_shape, limb_count>& limb_shapes() {
  static const auto shapes = make_shapes();
  return shapes;
}

std::array<limb_pose, limb_count> standing_pose(const JPH::Vec3 feet, const float yaw) {
  const auto parts = doll::standing_pose(to_glm(JPH::RVec3(feet)), yaw);
  std::array<limb_pose, limb_count> pose;
  for (size_t i = 0; i < limb_count; ++i) pose[i] = {to_jolt(parts[i].position), to_jolt(parts[i].rotation)};
  return pose;
}

}
