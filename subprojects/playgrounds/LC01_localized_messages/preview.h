#pragma once

#include <cstdint>

#include <devils_engine/lyricist/catalog.h>

namespace devils_engine::lc01 {

lyricist::entity_label read_entity(const lyricist::entity_ref& ref, std::string_view property,
                                   std::string_view form, std::string_view language);
void verify_preview(const lyricist::catalog& catalog, lyricist::language_id russian);
int show_preview(const lyricist::catalog& catalog, lyricist::language_id language, uint32_t frames);

} // namespace devils_engine::lc01
