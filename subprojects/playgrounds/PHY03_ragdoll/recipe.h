#pragma once

#include "simulation.h"

namespace devils_engine::phy03 {

// Поза прототипной куклы kinesis на ходу: шаг `stride` сгибает руки и бёдра, `lean` наклоняет
// грудь и голову. Рецепт тел — kinesis::prototype_doll::recipe.
std::array<transform, part_count> animated_pose(JPH::RVec3Arg feet, float yaw, float stride, float lean);

}
