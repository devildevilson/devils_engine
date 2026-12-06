#include "system.h"

#include <algorithm>

#include "devils_engine/bindings/env.h"
#include "devils_engine/utils/core.h"
#include "font.h"
#include "header.h"

namespace devils_engine {
namespace visage {

static char lua_system_registry_key;

system::system(const font_t* default_font) : default_font_(default_font) {
  if (default_font_ != nullptr && !default_font_->nkfont) utils::error{}("visage: the default font has no nk font");
  lua.open_libraries(sol::lib::base, sol::lib::bit32, sol::lib::coroutine, sol::lib::math, sol::lib::string,
                     sol::lib::table, sol::lib::utf8, sol::lib::os);
  lua_pushlightuserdata(lua.lua_state(), this);
  lua_rawsetp(lua.lua_state(), LUA_REGISTRYINDEX, &lua_system_registry_key);
}

system::~system() noexcept {
  lua_sethook(lua.lua_state(), nullptr, 0, 0);
}

sol::state& system::script_state() noexcept { return lua; }

sol::environment system::create_env() {
  auto env = bindings::create_env(lua);
  bindings::basic_functions(env);
  return env;
}

const font_t* system::default_font() const noexcept { return default_font_; }

nk_user_font* system::sized_font(const font_t* base, const float height) {
  if (base == nullptr) base = default_font_;
  if (base == nullptr) utils::error{}("visage: sized_font({}) without a font and without a default font", height);
  const int tex_id = base->nkfont->texture.id;
  for (auto& [b, h, uf] : sized_fonts_) {
    if (b == base && h == height) {
      uf->texture.id = tex_id; // атлас мог дойти до GPU уже после кэширования варианта
      return uf.get();
    }
  }
  // копируем базовый nkfont (query/width/userdata=font_t*/texture) и меняем только height
  auto uf = std::make_unique<nk_user_font>(*base->nkfont);
  uf->height = height;
  nk_user_font* ptr = uf.get();
  sized_fonts_.emplace_back(base, height, std::move(uf));
  return ptr;
}

void system::lua_hook(lua_State* L, lua_Debug* ar) {
  lua_rawgetp(L, LUA_REGISTRYINDEX, &lua_system_registry_key);
  auto* self = static_cast<system*>(lua_touserdata(L, -1));
  lua_pop(L, 1);
  if (self == nullptr || !self->calling_) return;

  self->instruction_counter_ += self->hook_interval_;
  const auto elapsed =
    std::chrono::duration_cast<std::chrono::microseconds>(clock_t::now() - self->call_started_).count();
  const auto& budget = self->budget_;
  const bool instructions_exceeded =
    budget.lua_instruction_limit != 0 && self->instruction_counter_ >= budget.lua_instruction_limit;
  const bool time_exceeded =
    budget.lua_wall_time_us != 0 && uint64_t(std::max<int64_t>(elapsed, 0)) >= budget.lua_wall_time_us;
  if (!instructions_exceeded && !time_exceeded) return;

  lua_getinfo(L, "nSl", ar);
  const std::string_view source(ar->source, ar->srclen);
  const std::string_view name(ar->name ? ar->name : "<unknown>");
  utils::error{}("visage: {} Lua {} budget exceeded after {} instructions / {} us. Context: {}:{}:{}", self->who_,
                 instructions_exceeded ? "instruction" : "wall-time", self->instruction_counter_, elapsed, source,
                 name, ar->currentline);
}

system::call_scope::call_scope(system& owner, const budget_config& budget, const std::string_view who) : owner_(owner) {
  if (owner_.calling_)
    utils::error{}("visage: Lua call of '{}' started inside the call of '{}'", who, owner_.who_);
  owner_.calling_ = true;
  owner_.budget_ = budget;
  owner_.who_.assign(who);
  owner_.instruction_counter_ = 0;
  owner_.call_started_ = clock_t::now();
  if (budget.lua_instruction_limit == 0 && budget.lua_wall_time_us == 0) return;
  const uint64_t interval = budget.lua_instruction_limit == 0 ? 10000u : std::min<uint64_t>(budget.lua_instruction_limit, 10000u);
  owner_.hook_interval_ = uint32_t(std::max<uint64_t>(interval, 1u));
  lua_sethook(owner_.lua.lua_state(), &system::lua_hook, LUA_MASKCOUNT, int(owner_.hook_interval_));
}

system::call_scope::~call_scope() noexcept {
  lua_sethook(owner_.lua.lua_state(), nullptr, 0, 0);
  owner_.calling_ = false;
}

} // namespace visage
} // namespace devils_engine
