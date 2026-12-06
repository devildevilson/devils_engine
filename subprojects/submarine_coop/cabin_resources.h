#pragma once

#include <filesystem>
#include <memory>

#include "screen_scripts.h"

namespace submarine_coop::interior {

// Reads the cabin module (resources/cabin): installs posts/cabin.tavl as the post table and layouts/captain.tavl as
// the captain's console layout of the process, and loads the screen scripts the posts name into one Lua host.
std::unique_ptr<screen_scripts> load_cabin(const std::filesystem::path& module);

}
