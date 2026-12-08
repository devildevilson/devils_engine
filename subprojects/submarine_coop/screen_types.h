#pragma once

#include <memory>
#include <string>
#include <vector>

#include "interior.h"

namespace devils_engine::playground {
class resource_session;
}

namespace submarine_coop::interior {

struct screen_source {
  station_id post = station_id::none;
  std::string name; // Chunk name for diagnostics.
  std::string text;
};

// The Lua screens of the cabin module: settings from posts/cabin.tavl and one script per scripted post. The module's
// registry stays open with them: the scripts take Lua modules from it (require) while the panels run.
struct cabin_sources {
  screen_settings settings;
  std::vector<screen_source> screens;
  std::shared_ptr<devils_engine::playground::resource_session> resources;

  std::vector<station_id> scripted() const {
    std::vector<station_id> out;
    for (const auto& screen : screens) out.push_back(screen.post);
    return out;
  }
};

}
