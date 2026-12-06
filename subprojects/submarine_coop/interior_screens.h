#pragma once

#include <memory>
#include <glm/mat4x4.hpp>

#include "interior_station.h"

namespace devils_engine::painter { struct graphics_base; struct assets_base; }
namespace devils_engine::playground { class render_resources; }

namespace submarine_coop::interior {

struct cabin_state;
struct cabin_sources;
class console;
class sonar_history;
inline constexpr uint32_t default_sonar_hz = 10;
inline constexpr uint32_t max_sonar_hz = 30;

class cabin_screens {
public:
  cabin_screens(devils_engine::playground::render_resources&, devils_engine::painter::graphics_base&,
                devils_engine::painter::assets_base&, const cabin_sources&, uint32_t sonar_hz);
  ~cabin_screens();

  // The cursor of the local console uses the same normalized coordinates as the display.
  // Posts with a Lua panel draw through cabin_panels: the focused one first, with the pointer the console latched,
  // and its commands go back to the console for the next tick. The others keep their C++ screens.
  void upload(devils_engine::painter::graphics_base&, const cabin_state&, console&, glm::vec3 eye, bool overview,
              const surface& optic_glass, uint32_t width, uint32_t height,
              const sonar_history&, const glm::mat4& cabin_to_view_frame, bool include_cabin);
  void clear(devils_engine::painter::graphics_base&);

private:
  struct data;
  std::unique_ptr<data> impl_;
};

}
