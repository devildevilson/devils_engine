#include "devils_engine/utils/chunk_address.h"

#include <array>
#include <cmath>

namespace devils_engine::utils {
namespace {

uint64_t mix(uint64_t value) noexcept {
  value += 0x9e3779b97f4a7c15ull;
  value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ull;
  value = (value ^ (value >> 27)) * 0x94d049bb133111ebull;
  return value ^ (value >> 31);
}

}

size_t chunk_key_hash::operator()(const chunk_key& key) const noexcept {
  return size_t(mix(uint64_t(key.x) ^ mix(uint64_t(key.y) ^ mix(uint64_t(key.z)))));
}

void rebase(chunk_address& address, const double span) noexcept {
  if (span <= 0.0) {
    return;
  }
  std::array<double*, 3> local{&address.position.x, &address.position.y, &address.position.z};
  std::array<int64_t*, 3> key{&address.key.x, &address.key.y, &address.key.z};
  for (uint32_t axis = 0; axis < 3; ++axis) {
    const double value = *local[axis];
    const int64_t steps = int64_t(std::floor(value / span));
    if (steps == 0) {
      continue;
    }
    *key[axis] += steps;
    *local[axis] = value - double(steps) * span;
  }
}

glm::dvec3 absolute_position(const chunk_address& address, const double span) noexcept {
  return glm::dvec3(double(address.key.x) * span + address.position.x,
                    double(address.key.y) * span + address.position.y,
                    double(address.key.z) * span + address.position.z);
}

glm::vec3 chunk_offset(const chunk_key& key, const chunk_key& origin, const double span) noexcept {
  return glm::vec3(float(double(key.x - origin.x) * span), float(double(key.y - origin.y) * span),
                   float(double(key.z - origin.z) * span));
}

}
