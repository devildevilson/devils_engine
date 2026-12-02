#pragma once

#include <devils_engine/lyricist/catalog.h>

namespace devils_engine::demiurg {
class module_system;
}

namespace devils_engine::lyricist {

// Modules must already be opened by their owner. Localization resources are TAVL
// objects in localization/, including all module candidates for the same path.
catalog compile_resources(demiurg::module_system& modules, const catalog_schema& schema,
                          std::string_view fallback, std::span<const std::string_view> required_keys = {});

} // namespace devils_engine::lyricist
