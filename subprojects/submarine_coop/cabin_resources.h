#pragma once

#include <filesystem>

#include "screen_types.h"

namespace submarine_coop::interior {

// Reads the cabin module (resources/cabin): installs posts/cabin.tavl as the post table, layouts/captain.tavl as the
// captain's console layout and scene/room.tavl and scene/equipment.tavl as the cabin's furniture of the process, and
// reads the kit and the screen scripts the posts name.
cabin_sources load_cabin(const std::filesystem::path& module);

}
