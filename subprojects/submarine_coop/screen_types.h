#pragma once

#include <string>
#include <vector>

#include "interior.h"

namespace submarine_coop::interior {

struct screen_source {
  station_id post = station_id::none;
  std::string name; // Chunk name for diagnostics.
  std::string text;
};

// The Lua screens of the cabin module: settings from posts/cabin.tavl, the kit and one script per scripted post.
struct cabin_sources {
  screen_settings settings;
  screen_source kit;
  std::vector<screen_source> screens;

  std::vector<station_id> scripted() const {
    std::vector<station_id> out;
    for (const auto& screen : screens) out.push_back(screen.post);
    return out;
  }
};

}
