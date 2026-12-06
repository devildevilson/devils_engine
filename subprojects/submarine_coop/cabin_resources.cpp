#include "cabin_resources.h"

#include <string>
#include <vector>

#include "devils_engine/playground/resource_session.h"

#include "cabin_geometry.h"

namespace submarine_coop::interior {

cabin_sources load_cabin(const std::filesystem::path& module) {
  devils_engine::playground::resource_session session(module);
  session.register_text("posts");
  session.register_text("layouts");
  session.register_text("scene");
  session.register_text("screens", "lua");
  session.parse({module});
  const std::string posts_id = "posts/cabin:1";
  const auto layout = load_posts(session.text(posts_id), (module / "posts/cabin.tavl").generic_string());
  load_captain_layout(session.text("layouts/captain:1"), (module / "layouts/captain.tavl").generic_string());
  load_room(session.text("scene/room:1"), (module / "scene/room.tavl").generic_string());
  load_equipment(session.text("scene/equipment:1"), (module / "scene/equipment.tavl").generic_string());
  const auto source = [&](const station_id post, const std::string& id) {
    return screen_source{post, (module / (id + ".lua")).generic_string(), session.text(id)};
  };
  cabin_sources result{layout.settings, source(station_id::none, layout.settings.kit), {}};
  for (const auto& binding : layout.screens) result.screens.push_back(source(binding.post, binding.script));
  return result;
}

}
