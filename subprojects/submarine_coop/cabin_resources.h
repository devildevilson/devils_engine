#pragma once

#include <filesystem>

#include "boat_design.h"
#include "screen_types.h"

namespace submarine_coop::interior {

// Reads the cabin module (resources/cabin): installs the boat set's posts (turned into the cabin's axes) with the screen
// settings of posts/cabin.tavl as the post table, layouts/captain.tavl as the captain's console layout and
// scene/equipment.tavl as the posts' equipment of the process, and loads every Lua script of screens/ (the post screens
// and the modules they require).
cabin_sources load_cabin(const std::filesystem::path& module, const boat::boat_layout& set);
// A module with Lua scripts in screens/ only, loaded the same way (for checks of the panels' host).
std::shared_ptr<devils_engine::playground::resource_session> load_screen_modules(const std::filesystem::path& module);

}
