#include "recipe.h"

#include <cmath>

#include "devils_engine/kinesis/jolt/convert.h"

namespace devils_engine::phy03 {
namespace {

namespace doll = kinesis::prototype_doll;
using kinesis::jolt::to_glm;
using kinesis::jolt::to_jolt;

constexpr uint32_t cloth = 0x427d9c;
constexpr uint32_t leg = 0x344956;
constexpr uint32_t skin = 0xe7a978;
constexpr std::array<uint32_t, part_count> paint{leg, cloth, skin, cloth, skin, cloth, skin, leg, leg, leg, leg};

primitive primitive_of(const doll::form kind) {
  switch (kind) {
    case doll::form::box: return primitive::box;
    case doll::form::sphere: return primitive::sphere;
    case doll::form::capsule: return primitive::capsule;
  }
  return primitive::box;
}

std::array<geometry, part_count> make_geometry() {
  std::array<geometry, part_count> result;
  for (size_t i = 0; i < part_count; ++i) {
    const auto& shape = doll::shapes()[i];
    result[i] = {primitive_of(shape.kind), to_jolt(shape.size), paint[i]};
  }
  return result;
}

}

const std::array<geometry, part_count>& ragdoll_geometry() {
  static const auto shapes = make_geometry();
  return shapes;
}

std::array<transform, part_count> animated_pose(const JPH::RVec3Arg feet, const float yaw,
                                                const float stride, const float lean) {
  const std::array<float, part_count> bend{0, lean, -lean * .4f, -stride * .24f, 0,
    stride * .24f, 0, stride * .26f, 0, -stride * .26f, 0};
  const auto parts = doll::pose(to_glm(feet), yaw, doll::standing_pelvis_height + .015f * std::abs(stride), bend);
  std::array<transform, part_count> pose;
  for (size_t i = 0; i < part_count; ++i) pose[i] = {to_jolt(parts[i].position), to_jolt(parts[i].rotation)};
  return pose;
}

}
