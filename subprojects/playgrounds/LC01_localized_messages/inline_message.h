#pragma once

#include <string>

#include <devils_engine/bindings/lua_header.h>

struct nk_context;

namespace devils_engine::visage {
struct font_t;
class user_interface;
} // namespace devils_engine::visage

namespace devils_engine::lc01 {

// Leave room inside the clip for Nuklear's half-pixel offset and centered outline.
inline constexpr float outline_gutter = 2.0f;

class inline_message {
public:
  inline_message(visage::user_interface& ui, const visage::font_t& italic);
  sol::object draw(const sol::table& fragments, const sol::table& terms, sol::this_state state);
  bool button(const sol::table& fragments);
  void show_tooltip();

private:
  visage::user_interface& ui_;
  nk_context& context_;
  const visage::font_t& italic_;
  std::string tooltip_;
};

} // namespace devils_engine::lc01
