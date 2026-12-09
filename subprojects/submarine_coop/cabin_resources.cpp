#include "cabin_resources.h"

#include <format>
#include <string>
#include <vector>

#include "devils_engine/bindings/lua_script_resource.h"
#include "devils_engine/demiurg/synchronous_loader.h"
#include "devils_engine/playground/resource_session.h"
#include "devils_engine/utils/error.h"

#include "cabin_geometry.h"
#include "frame.h"

namespace submarine_coop::interior {
namespace {

using devils_engine::bindings::lua_script_resource;
using devils_engine::playground::resource_session;
using devils_engine::utils::error;

void register_screens(resource_session& session) {
  session.registry().register_type<lua_script_resource>("screens", "lua");
}

// Every script of screens/ is loaded at once: the panels' require reads modules while they draw.
void load_screens(resource_session& session, const std::filesystem::path& module) {
  std::vector<lua_script_resource*> scripts;
  if (session.registry().directory("screens", scripts) == 0)
    error{}("submarine_coop screens: module '{}' has no Lua scripts in screens/", module.generic_string());
  devils_engine::demiurg::synchronous_loader loader;
  for (auto* script : scripts) loader.load(script);
}

}

std::shared_ptr<resource_session> load_screen_modules(const std::filesystem::path& module) {
  auto session = std::make_shared<resource_session>(module);
  register_screens(*session);
  session->parse({module});
  load_screens(*session, module);
  return session;
}

cabin_sources load_cabin(const std::filesystem::path& module, const boat::boat_layout& set) {
  auto session = std::make_shared<resource_session>(module);
  session->register_text("posts");
  session->register_text("layouts");
  session->register_text("scene");
  register_screens(*session);
  session->parse({module});
  load_screens(*session, module);
  const std::string posts_id = "posts/cabin:1";
  const auto glm_of = [](const boat::Vec3 v) { return glm::vec3(v.GetX(), v.GetY(), v.GetZ()); };
  std::vector<post_spec> posts;
  for (const auto& post : set.posts) {
    posts.push_back({post.id, post.label, cabin_from_set(glm_of(post.top_left)), cabin_from_set(glm_of(post.across)),
                     cabin_from_set(glm_of(post.down)), post.screen});
  }
  const auto layout = load_posts(posts, session->text(posts_id),
                                 std::format("{} + boat set '{}'", (module / "posts/cabin.tavl").generic_string(), set.name));
  load_captain_layout(session->text("layouts/captain:1"), (module / "layouts/captain.tavl").generic_string());
  load_equipment(session->text("scene/equipment:1"), (module / "scene/equipment.tavl").generic_string());
  cabin_sources result{layout.settings, {}, session};
  for (const auto& binding : layout.screens) {
    const auto* script = session->registry().get<lua_script_resource>(binding.script);
    if (script == nullptr)
      error{}("submarine_coop screens: post '{}' names script '{}' that is not in screens/ of '{}'", station_name(binding.post),
              binding.script, module.generic_string());
    result.screens.push_back({binding.post, (module / (binding.script + ".lua")).generic_string(), script->text});
  }
  return result;
}

}
