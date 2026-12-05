#pragma once

#include <cstdint>

namespace submarine_coop {

inline constexpr uint32_t tick_hz = 60;
inline constexpr float tick_seconds = 1.0f / tick_hz;
inline constexpr float coasting_drag = .28f;

struct helm {
  float thrust = 0.0f;
  float rudder = 0.0f;
  float vertical_thrust = 0.0f;
  bool brake = false;
  bool powered = true;
  bool coast = false;
};

}
