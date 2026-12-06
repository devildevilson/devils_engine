#ifndef DEVILS_ENGINE_BINDINGS_NUKLEAR_H
#define DEVILS_ENGINE_BINDINGS_NUKLEAR_H

// The project Nuklear API for Lua, bound to one nk_context.

#include <memory>

#include "lua_header.h"

struct nk_context;

namespace devils_engine {
namespace bindings {

struct nk;

// Installs target.nk: every function of that table works on `context`. Several bindings live side by side,
// each in its own environment (the screen interface, the panels in the world), with no global context.
// Besides the widgets: nk.canvas draws primitives into the current window, nk.input reads the mouse of
// the context. The Lua functions keep a pointer to the binding's state: the binding must outlive every call
// of them, and the context must outlive the binding.
class nk_binding {
public:
  nk_binding(sol::table target, nk_context* context);
  ~nk_binding() noexcept;
  nk_binding(nk_binding&&) noexcept;
  nk_binding& operator=(nk_binding&&) noexcept;
  nk_binding(const nk_binding&) = delete;
  nk_binding& operator=(const nk_binding&) = delete;

  nk_context* context() const noexcept;
  // The installed nk table; visage adds its own functions (fonts, images) to it.
  sol::table table() const noexcept { return table_; }

private:
  std::unique_ptr<nk> state_;
  sol::table table_;
};

} // namespace bindings
} // namespace devils_engine

#endif
