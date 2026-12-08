#pragma once

#include <array>
#include <cstddef>

#include <glm/gtc/quaternion.hpp>
#include <glm/vec3.hpp>

#include "devils_engine/kinesis/jolt_minimal.h"

// Кукла для быстрого прототипирования: 11 тел, 10 суставов, 70 кг, рост около 1,8 м. Рецепт
// пришёл из PHY03 (копией жил и в PHY05). Временная: её заменит нейтральная модель поприличнее,
// поэтому на её размеры не стоит завязывать игровые правила.
//
// Начало координат позы — точка под ногами, лицо смотрит по +X, верх — +Y. Каждая часть
// висит на суставе: якорь в родителе совпадает с якорем в части.
namespace devils_engine::kinesis::prototype_doll {

enum class part : size_t {
  pelvis, chest, head, left_arm, left_forearm, right_arm, right_forearm,
  left_thigh, left_shin, right_thigh, right_shin, count
};
inline constexpr size_t part_count = size_t(part::count);

enum class form { box, sphere, capsule };

struct part_shape {
  form kind;
  // Половины сторон коробки, (радиус, 0, радиус) шара или (радиус, половина цилиндра, радиус).
  glm::vec3 size;
  float mass;
};

// Сустав части с родителем. У таза родителя нет (-1). Шарнир (hinge_sign ±1) сгибается вокруг
// оси Z части от 0 до limit_degrees; иначе сустав — конус limit_degrees с кручением
// ±twist_degrees.
struct joint {
  const char* name;
  int parent;
  glm::vec3 anchor_parent;
  glm::vec3 anchor_child;
  float hinge_sign;
  float limit_degrees;
  float twist_degrees;
};

struct part_pose {
  glm::vec3 position{0};
  glm::quat rotation = glm::quat::wxyz(1, 0, 0, 0);
};

// Высота таза над ногами у стоящей куклы.
inline constexpr float standing_pelvis_height = .875f;

const std::array<part_shape, part_count>& shapes();
const std::array<joint, part_count>& joints();

// Поза по сгибам: таз на `pelvis_height` над `feet`, повёрнут на `yaw` вокруг вертикали;
// `bend[i]` — поворот части i вокруг её оси Z относительно родителя, радианы (`bend[0]` не
// используется). Части ставятся так, чтобы якоря каждого сустава совпали.
std::array<part_pose, part_count> pose(const glm::vec3& feet, float yaw, float pelvis_height,
                                       const std::array<float, part_count>& bend);
// Стоя, без сгибов.
std::array<part_pose, part_count> standing_pose(const glm::vec3& feet, float yaw);

// Рецепт Jolt в позе стоя: тела на слое `layer`, соседние части друг с другом не сталкиваются,
// рецепт стабилизирован. Рецепт неизменяем и годится для любого числа кукол.
ref<JPH::RagdollSettings> recipe(object_layer layer);

}
