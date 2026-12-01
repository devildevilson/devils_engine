#include "pose_player.h"

#include <ozz/animation/offline/animation_builder.h>
#include <ozz/animation/offline/raw_animation.h>
#include <ozz/animation/runtime/animation.h>
#include <ozz/animation/runtime/sampling_job.h>
#include <ozz/base/maths/soa_transform.h>

#include <devils_engine/utils/error.h>

namespace devils_engine::pf11 {
namespace {

using ozz::math::Float3;
using ozz::math::Quaternion;

void fill_track(ozz::animation::offline::RawAnimation::JointTrack& target, const track& source) {
  for (size_t i = 0; i < source.times.size(); ++i) {
    const float time = source.times[i];
    const auto& v = source.values[i];
    switch (source.target) {
      case property::translation: target.translations.push_back({time, Float3(v.x, v.y, v.z)}); break;
      case property::scale: target.scales.push_back({time, Float3(v.x, v.y, v.z)}); break;
      case property::rotation: {
        const auto q = glm::normalize(glm::quat(v.w, v.x, v.y, v.z));
        target.rotations.push_back({time, Quaternion(q.x, q.y, q.z, q.w)});
        break;
      }
      case property::weights: break;
    }
  }
}

} // namespace

struct pose_player::ozz_state {
  ozz::unique_ptr<ozz::animation::Animation> animation;
  ozz::animation::SamplingJob::Context context;
  std::vector<ozz::math::SoaTransform> sampled;
  std::vector<node_transform> transforms;
};

pose_player::pose_player(const model& asset, const uint32_t clip_number)
  : asset_(asset), clip_number_(clip_number), locals_(asset.nodes.size()) {
  if (clip_number == 0) return;
  const auto& source = asset.clips[clip_number - 1];
  ozz::animation::offline::RawAnimation raw;
  raw.name = source.name.c_str();
  raw.duration = source.duration > 0.0f ? source.duration : 1.0f;
  raw.tracks.resize(asset.nodes.size());
  bool sampled = false;
  for (const auto& channel : source.tracks) {
    if (channel.step || channel.target == property::weights) continue;
    fill_track(raw.tracks[channel.node_index], channel);
    sampled = true;
  }
  if (!sampled) return;
  ozz_ = std::make_unique<ozz_state>();
  ozz_->animation = ozz::animation::offline::AnimationBuilder{}(raw);
  if (!ozz_->animation) utils::error{}("PF11: Ozz could not build clip '{}'", source.name);
  ozz_->context.Resize(ozz_->animation->num_tracks());
  ozz_->sampled.resize(ozz_->animation->num_soa_tracks());
  ozz_->transforms.resize(asset.nodes.size());
}

pose_player::~pose_player() = default;

bool pose_player::uses_ozz() const noexcept { return bool(ozz_); }

void pose_player::sample(const float time, const std::span<glm::mat4> matrices, const std::span<float> weights) {
  if (ozz_) {
    ozz::animation::SamplingJob job;
    job.animation = ozz_->animation.get();
    job.context = &ozz_->context;
    job.ratio = time / job.animation->duration();
    job.output = {ozz_->sampled.data(), ozz_->sampled.size()};
    if (!job.Run()) utils::error{}("PF11: Ozz could not sample clip {}", clip_number_);

    for (size_t block = 0; block < ozz_->sampled.size(); ++block) {
      const auto& pose = ozz_->sampled[block];
      const ozz::math::SimdFloat4 ts[] = {pose.translation.x, pose.translation.y, pose.translation.z};
      const ozz::math::SimdFloat4 rs[] = {pose.rotation.x, pose.rotation.y, pose.rotation.z, pose.rotation.w};
      const ozz::math::SimdFloat4 ss[] = {pose.scale.x, pose.scale.y, pose.scale.z};
      ozz::math::SimdFloat4 t[4], r[4], s[4];
      ozz::math::Transpose3x4(ts, t);
      ozz::math::Transpose4x4(rs, r);
      ozz::math::Transpose3x4(ss, s);
      for (size_t lane = 0; lane < 4 && block * 4 + lane < ozz_->transforms.size(); ++lane) {
        float tv[4], rv[4], sv[4];
        ozz::math::StorePtrU(t[lane], tv);
        ozz::math::StorePtrU(r[lane], rv);
        ozz::math::StorePtrU(s[lane], sv);
        ozz_->transforms[block * 4 + lane] = {
          glm::vec3(tv[0], tv[1], tv[2]), glm::quat(rv[3], rv[0], rv[1], rv[2]), glm::vec3(sv[0], sv[1], sv[2])};
      }
    }
  }
  const auto sampled = ozz_ ? std::span<const node_transform>(ozz_->transforms) : std::span<const node_transform>{};
  asset_.sample_pose(clip_number_, time, locals_, matrices, weights, sampled);
}

} // namespace devils_engine::pf11
