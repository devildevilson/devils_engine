#pragma once

#include <devils_engine/bindings/lua_header.h>
#include <devils_engine/lyricist/catalog.h>

namespace devils_engine::lyricist {

// The catalog and this adapter must outlive the Lua environment to which they are bound.
class lua_catalog {
public:
  lua_catalog(const catalog& translations, language_id language, entity_reader read_entity = {});
  void bind(sol::table env);
  void select_language(language_id language) noexcept;

private:
  sol::table localize(const std::string& key, sol::optional<sol::table> args, sol::this_state state) const;

  const catalog& translations_;
  language_id language_;
  entity_reader read_entity_;
};

} // namespace devils_engine::lyricist
