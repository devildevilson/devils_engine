#include "ragdoll.h"

#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Constraints/HingeConstraint.h>
#include <Jolt/Physics/Constraints/SwingTwistConstraint.h>
#include <Jolt/Physics/Ragdoll/Ragdoll.h>

#include "devils_engine/utils/error.h"

namespace devils_engine::phy05 {
namespace {

using JPH::Vec3;

struct joint_recipe {
  const char* name;
  int parent;
  Vec3 anchor_parent;
  Vec3 anchor_child;
  float hinge_sign;
  float swing_or_hinge_degrees;
  float twist_degrees;
};

// Якоря, пределы и массы — как в PHY03 (recipe.cpp).
const std::array<joint_recipe, limb_count> joints{{
  {"pelvis", -1, {0, 0, 0}, {0, 0, 0}, 0, 0, 0},
  {"chest", 0, {0, .12f, 0}, {0, -.20f, 0}, 0, 30, 24},
  {"head", 1, {0, .22f, 0}, {0, -.18f, 0}, 0, 43, 45},
  {"left arm", 1, {0, .14f, -.235f}, {0, .14f, 0}, 0, 75, 50},
  {"left forearm", 3, {0, -.15f, 0}, {0, .125f, 0}, 1, 135, 0},
  {"right arm", 1, {0, .14f, .235f}, {0, .14f, 0}, 0, 75, 50},
  {"right forearm", 5, {0, -.15f, 0}, {0, .125f, 0}, 1, 135, 0},
  {"left thigh", 0, {0, -.10f, -.115f}, {0, .195f, 0}, 0, 66, 38},
  {"left shin", 7, {0, -.205f, 0}, {0, .18f, 0}, -1, 115, 0},
  {"right thigh", 0, {0, -.10f, .115f}, {0, .195f, 0}, 0, 66, 38},
  {"right shin", 9, {0, -.205f, 0}, {0, .18f, 0}, -1, 115, 0},
}};

// Плотности дают телу 71,5 л на 70 кг: на воде оно едва держится, грудью вверх.
const std::array<limb_shape, limb_count> shapes{{
  {limb_form::box, {.123f, .115f, .192f}, 12, 1.0f},
  {limb_form::box, {.135f, .205f, .172f}, 19, .85f},
  {limb_form::sphere, {.145f, 0, .145f}, 5, 1.05f},
  {limb_form::capsule, {.070f, .080f, .070f}, 3, 1.05f},
  {limb_form::capsule, {.059f, .085f, .059f}, 2, 1.05f},
  {limb_form::capsule, {.070f, .080f, .070f}, 3, 1.05f},
  {limb_form::capsule, {.059f, .085f, .059f}, 2, 1.05f},
  {limb_form::capsule, {.089f, .110f, .089f}, 8, 1.05f},
  {limb_form::capsule, {.075f, .108f, .075f}, 4, 1.05f},
  {limb_form::capsule, {.089f, .110f, .089f}, 8, 1.05f},
  {limb_form::capsule, {.075f, .108f, .075f}, 4, 1.05f},
}};

JPH::RefConst<JPH::Shape> make_shape(const limb_shape& shape) {
  switch (shape.form) {
    case limb_form::box: return new JPH::BoxShape(shape.size, .025f);
    case limb_form::sphere: return new JPH::SphereShape(shape.size.GetX());
    case limb_form::capsule: return new JPH::CapsuleShape(shape.size.GetY(), shape.size.GetX());
  }
  utils::error{}("PHY05 ragdoll: unknown limb form {}", int(shape.form));
}

}

const std::array<limb_shape, limb_count>& limb_shapes() { return shapes; }

std::array<limb_pose, limb_count> standing_pose(const Vec3 feet, const float yaw) {
  std::array<limb_pose, limb_count> pose;
  pose[0] = {feet + Vec3(0, .875f, 0), JPH::Quat::sRotation(Vec3::sAxisY(), yaw)};
  for (size_t i = 1; i < pose.size(); ++i) {
    const auto& joint = joints[i];
    const auto& parent = pose[size_t(joint.parent)];
    pose[i].rotation = parent.rotation;
    pose[i].position = parent.position + parent.rotation * (joint.anchor_parent - joint.anchor_child);
  }
  return pose;
}

JPH::Ref<JPH::RagdollSettings> make_ragdoll(const JPH::ObjectLayer layer) {
  JPH::Ref<JPH::RagdollSettings> settings = new JPH::RagdollSettings;
  settings->mSkeleton = new JPH::Skeleton;
  const auto rest = standing_pose(Vec3::sZero(), 0);
  std::array<JPH::Mat44, limb_count> rest_matrices;
  for (size_t i = 0; i < joints.size(); ++i) {
    const auto& joint = joints[i];
    settings->mSkeleton->AddJoint(joint.name, joint.parent);
    auto& body = settings->mParts.emplace_back();
    body.SetShape(make_shape(shapes[i]));
    body.mPosition = JPH::RVec3(rest[i].position);
    body.mRotation = rest[i].rotation;
    body.mObjectLayer = layer;
    body.mMotionType = JPH::EMotionType::Dynamic;
    body.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
    body.mMassPropertiesOverride.mMass = shapes[i].mass;
    body.mFriction = .65f;
    body.mLinearDamping = .17f;
    body.mAngularDamping = .27f;
    rest_matrices[i] = JPH::Mat44::sRotationTranslation(rest[i].rotation, rest[i].position);
    if (joint.parent < 0) continue;

    const auto& parent = rest[size_t(joint.parent)];
    const auto anchor = parent.position + parent.rotation * joint.anchor_parent;
    const auto child_anchor = rest[i].position + rest[i].rotation * joint.anchor_child;
    const auto separation = (anchor - child_anchor).Length();
    if (separation > .0001f)
      utils::error{}("PHY05 ragdoll joint '{}': bind anchors separated by {} m, limit 0.0001 m", joint.name, separation);

    if (joint.hinge_sign != 0) {
      auto* hinge = new JPH::HingeConstraintSettings;
      hinge->mPoint1 = hinge->mPoint2 = JPH::RVec3(anchor);
      hinge->mHingeAxis1 = hinge->mHingeAxis2 = joint.hinge_sign * Vec3::sAxisZ();
      hinge->mNormalAxis1 = hinge->mNormalAxis2 = Vec3::sAxisY();
      hinge->mLimitsMin = 0;
      hinge->mLimitsMax = JPH::DegreesToRadians(joint.swing_or_hinge_degrees);
      hinge->mMaxFrictionTorque = .8f;
      body.mToParent = hinge;
    } else {
      auto* swing = new JPH::SwingTwistConstraintSettings;
      swing->mPosition1 = swing->mPosition2 = JPH::RVec3(anchor);
      swing->mTwistAxis1 = swing->mTwistAxis2 = i <= size_t(limb::head) ? Vec3::sAxisY() : -Vec3::sAxisY();
      swing->mPlaneAxis1 = swing->mPlaneAxis2 = Vec3::sAxisX();
      swing->mNormalHalfConeAngle = swing->mPlaneHalfConeAngle = JPH::DegreesToRadians(joint.swing_or_hinge_degrees);
      swing->mTwistMaxAngle = JPH::DegreesToRadians(joint.twist_degrees);
      swing->mTwistMinAngle = -swing->mTwistMaxAngle;
      swing->mMaxFrictionTorque = 1.4f;
      body.mToParent = swing;
    }
  }

  // Плечи и бёдра в исходной позе пересекаются: соседние звенья друг с другом не сталкиваются.
  settings->DisableParentChildCollisions(rest_matrices.data());
  if (!settings->Stabilize())
    utils::error{}("PHY05 ragdoll: Jolt could not stabilize {} linked bodies", settings->mParts.size());
  settings->CalculateBodyIndexToConstraintIndex();
  settings->CalculateConstraintIndexToBodyIdxPair();
  return settings;
}

}
