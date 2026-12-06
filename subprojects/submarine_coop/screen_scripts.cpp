#include "screen_scripts.h"

#include <cmath>
#include <format>
#include <optional>
#include <tuple>
#include <utility>

#include <glm/geometric.hpp>

#include "devils_engine/bindings/critical_error.h"
#include "devils_engine/bindings/data_conversion.h"
#include "devils_engine/bindings/env.h"
#include "devils_engine/utils/error.h"

namespace submarine_coop::interior {

// The copy of the boat a script sees. Lists count from 1 as in Lua; 0 means none.
struct view_motion {
  double forward_speed;
  double vertical_speed;
  double depth;
  double heading;
};
struct view_power {
  bool engines;
};
struct view_breaker {
  std::vector<std::string> condition;
};
struct view_status {
  int64_t module;
  bool faults_only;
};
struct view_contact {
  std::string name;
  double range;
  bool marked;
};
struct view_radio {
  bool signal;
  int64_t selected;
  std::vector<view_contact> contacts;
};
struct view_locker {
  int64_t selected;
  std::vector<int64_t> stock;
};
struct view_crew {
  std::vector<int64_t> pockets;
};
struct screen_view {
  int64_t tick;
  view_motion motion;
  view_power power;
  view_breaker breaker;
  view_status status;
  view_radio radio;
  view_locker locker;
  view_crew crew;
};

namespace {

using devils_engine::utils::error;
namespace bindings = devils_engine::bindings;

std::string_view fault_name(const fault value) {
  switch (value) {
    case fault::arcing: return "arcing";
    case fault::burnt: return "burnt";
    case fault::burning: return "burning";
    case fault::fixed: return "fixed";
  }
  error{}("submarine_coop screens: unknown fault {}", int(value));
}

screen_view make_view(const cabin_state& state) {
  const auto& ship = state.ship;
  const auto& motion = state.motion;
  screen_view view{
    .tick = int64_t(state.tick),
    .motion = {motion.forward_speed, motion.vertical_speed, -motion.position.y, motion.heading},
    .power = {ship.power.engines},
    .breaker = {},
    .status = {ship.status.module + 1, ship.status.faults_only},
    .radio = {motion.preview_contacts, int64_t(ship.radio.selected) + 1, {}},
    .locker = {int64_t(ship.locker.slot) + 1, {}},
    .crew = {}};
  for (const auto condition : ship.breaker.condition) view.breaker.condition.emplace_back(fault_name(condition));
  for (const auto& contact : preview_contacts()) {
    // The screen has always printed the single-precision distance.
    const float range = glm::distance(contact.position, motion.position);
    const bool marked = ship.radio.mark && ship.radio.mark->position == contact.position;
    view.radio.contacts.push_back({std::string(contact.name), double(range), marked});
  }
  for (const auto count : ship.locker.stock) view.locker.stock.push_back(count);
  for (const auto count : state.crew.pockets) view.crew.pockets.push_back(count);
  return view;
}

// `ui` of draw. It forwards to the painter of the current call and refuses use outside it.
class screen_ui {
public:
  screen_painter* painter = nullptr;
  std::string_view post;

  float width() const { return target().size().x; }
  float height() const { return target().size().y; }
  void fill(const float x, const float y, const float w, const float h, const uint32_t rgb, const sol::optional<float> radius) const {
    target().fill(x, y, w, h, colour(rgb), radius.value_or(0.0f));
  }
  void line(const float x1, const float y1, const float x2, const float y2, const uint32_t rgb,
            const sol::optional<float> weight) const {
    target().line(x1, y1, x2, y2, colour(rgb), weight.value_or(2.0f));
  }
  void disc(const float x, const float y, const float radius_px, const uint32_t rgb) const {
    target().disc(x, y, radius_px, colour(rgb));
  }
  void text(const float x, const float y, const float w, const float h, const std::string_view value, const int size_px,
            const uint32_t rgb, const sol::optional<std::string_view> align, const sol::optional<float> padding) const {
    target().text(x, y, w, h, value, size_px, colour(rgb), alignment(align.value_or("left")), padding.value_or(4.0f));
  }

private:
  screen_painter& target() const {
    if (painter == nullptr) error{}("submarine_coop screen '{}': ui is used outside draw", post);
    return *painter;
  }
  uint32_t colour(const uint32_t rgb) const {
    if (rgb > 0xffffff) error{}("submarine_coop screen '{}': colour {:#x} is not 0xRRGGBB", post, rgb);
    return rgb;
  }
  screen_painter::align alignment(const std::string_view name) const {
    if (name == "left") return screen_painter::align::left;
    if (name == "centre") return screen_painter::align::centre;
    if (name == "right") return screen_painter::align::right;
    error{}("submarine_coop screen '{}': text alignment '{}' is not left, centre or right", post, name);
  }
};

// `cmd` of input: the closed vocabulary of the post with a budget per call.
class screen_commands {
public:
  station_id post = station_id::none;
  std::string_view name;
  std::vector<command>* out = nullptr;
  size_t first = 0;
  uint32_t limit = 0;
  uint64_t refusals = 0;

  std::tuple<bool, sol::optional<std::string>> send(const std::string_view verb_text, const sol::variadic_args args) {
    if (out == nullptr) error{}("submarine_coop screen '{}': cmd is used outside input", name);
    const auto what = verb_by_name(verb_text);
    if (!what) return refuse(std::format("unknown command '{}'", verb_text));
    if (!allowed(post, *what)) return refuse(std::format("'{}' is not offered by this post", verb_text));
    const auto& schema = schema_of(*what);
    const size_t expected = schema.argument == verb_argument::none ? 0
                          : schema.argument == verb_argument::point ? schema.count : 1;
    if (args.size() != expected) return refuse(std::format("'{}' takes {} arguments, got {}", verb_text, expected, args.size()));
    command order{post, *what};
    for (size_t i = 0; i < expected; ++i) {
      const sol::object value = args[i];
      if (value.get_type() != sol::type::number) return refuse(std::format("'{}' argument {} is not a number", verb_text, i + 1));
      const double number = value.as<double>();
      if (!std::isfinite(number)) return refuse(std::format("'{}' argument {} is not finite", verb_text, i + 1));
      switch (schema.argument) {
        case verb_argument::index:
          if (std::floor(number) != number || number < 1 || number > schema.count)
            return refuse(std::format("'{}' index {} is outside 1..{}", verb_text, number, schema.count));
          order.index = int32_t(number) - 1;
          break;
        case verb_argument::number:
          if (schema.limit > 0 && std::abs(number) > schema.limit)
            return refuse(std::format("'{}' value {} is outside -{}..{}", verb_text, number, schema.limit, schema.limit));
          order.value.x = number;
          break;
        case verb_argument::point: order.value[int(i)] = number; break;
        case verb_argument::none: break;
      }
    }
    // A setpoint sent again within one input replaces the earlier value and costs nothing more.
    if (schema.argument == verb_argument::number || schema.argument == verb_argument::point) {
      for (size_t i = first; i < out->size(); ++i) {
        if ((*out)[i].what == *what) {
          (*out)[i] = order;
          return {true, sol::nullopt};
        }
      }
    }
    if (out->size() - first >= limit) return refuse(std::format("the budget of {} commands per input is spent", limit));
    out->push_back(order);
    return {true, sol::nullopt};
  }

private:
  std::tuple<bool, sol::optional<std::string>> refuse(std::string reason) {
    ++refusals;
    return {false, std::move(reason)};
  }
};

char host_key;
constexpr int hook_interval = 1000;

} // namespace

struct screen_scripts::impl {
  struct post_script {
    station_id post;
    std::string name;
    sol::environment env;
    sol::protected_function draw;
    sol::protected_function input;
    sol::object operator_table;
  };

  // Declared first: every Lua reference below dies before the state.
  sol::state lua;
  screen_settings settings;
  std::vector<post_script> scripts;
  screen_ui ui;
  screen_commands commands;
  sol::object ui_object;
  sol::object commands_object;
  station_id focused = station_id::none;
  uint64_t instructions = 0;
  bool exhausted = false;

  static void count_instructions(lua_State* L, lua_Debug*) {
    lua_rawgetp(L, LUA_REGISTRYINDEX, &host_key);
    auto* self = static_cast<impl*>(lua_touserdata(L, -1));
    lua_pop(L, 1);
    if (self == nullptr) return;
    self->instructions += hook_interval;
    if (self->instructions <= self->settings.instructions_per_call) return;
    self->exhausted = true;
    luaL_error(L, "instruction budget exhausted");
  }

  explicit impl(const screen_settings& value) : settings(value) {
    lua.open_libraries(sol::lib::base, sol::lib::coroutine, sol::lib::math, sol::lib::string, sol::lib::table,
                       sol::lib::utf8, sol::lib::os);
    bindings::install_critical_error_policy(lua.lua_state());
    lua_pushlightuserdata(lua.lua_state(), this);
    lua_rawsetp(lua.lua_state(), LUA_REGISTRYINDEX, &host_key);
    lua_sethook(lua.lua_state(), &impl::count_instructions, LUA_MASKCOUNT, hook_interval);

    lua.new_usertype<screen_ui>("screen_ui", sol::no_constructor,
      "width", &screen_ui::width, "height", &screen_ui::height, "fill", &screen_ui::fill, "line", &screen_ui::line,
      "disc", &screen_ui::disc, "text", &screen_ui::text);
    lua.new_usertype<screen_commands>("screen_commands", sol::no_constructor, "send", &screen_commands::send);
    ui_object = sol::make_object(lua, &ui);
    commands_object = sol::make_object(lua, &commands);
    commands.limit = settings.commands_per_input;
  }

  ~impl() {
    // Drop references before the state closes.
    for (auto& script : scripts) script.operator_table = sol::object();
  }

  template <class... Args>
  void call(const post_script& script, const char* function, const sol::protected_function& body, Args&&... args) {
    instructions = 0;
    exhausted = false;
    const auto result = body(std::forward<Args>(args)...);
    bindings::rethrow_critical_error(lua.lua_state());
    if (exhausted) {
      error{}("submarine_coop screen '{}' ({}): {} exceeded the budget of {} instructions", station_name(script.post),
              script.name, function, settings.instructions_per_call);
    }
    if (!result.valid()) {
      const sol::error failure = result;
      error{}("submarine_coop screen '{}' ({}): {} failed: {}", station_name(script.post), script.name, function, failure.what());
    }
  }

  void run_chunk(const post_script& script, const screen_source& source) {
    auto chunk = lua.load(source.text, "@" + source.name, sol::load_mode::text);
    if (!chunk.valid()) {
      const sol::error failure = chunk;
      error{}("submarine_coop screen '{}': cannot load {}: {}", station_name(script.post), source.name, failure.what());
    }
    sol::protected_function body = chunk;
    sol::set_environment(script.env, body);
    call(script, "the chunk", body);
  }

  post_script* find(const station_id post) {
    for (auto& script : scripts) {
      if (script.post == post) return &script;
    }
    return nullptr;
  }

  post_script& require(const station_id post) {
    auto* script = find(post);
    if (script == nullptr) error{}("submarine_coop screens: post '{}' has no screen script", station_name(post));
    return *script;
  }

  sol::object operator_of(const post_script& script) const {
    return script.post == focused ? script.operator_table : sol::make_object(lua, sol::lua_nil);
  }
};

screen_scripts::screen_scripts(const screen_settings& settings, const screen_source& kit,
                               const std::span<const screen_source> screens)
  : impl_(std::make_unique<impl>(settings)) {
  auto& host = *impl_;
  host.scripts.reserve(screens.size());
  for (const auto& source : screens) {
    if (source.post == station_id::none || host.find(source.post) != nullptr)
      error{}("submarine_coop screens: script {} names post '{}' that is absent or already scripted", source.name,
              station_name(source.post));
    auto& script = host.scripts.emplace_back(impl::post_script{
      source.post, source.name, bindings::create_env(host.lua), {}, {}, sol::lua_nil});
    host.run_chunk(script, kit);
    host.run_chunk(script, source);
    const sol::object draw = script.env["draw"];
    const sol::object input = script.env["input"];
    if (draw.get_type() != sol::type::function)
      error{}("submarine_coop screen '{}' ({}): the script defines no draw function", station_name(source.post), source.name);
    if (input.get_type() != sol::type::function && input.get_type() != sol::type::lua_nil)
      error{}("submarine_coop screen '{}' ({}): input is not a function", station_name(source.post), source.name);
    script.draw = draw;
    if (input.get_type() == sol::type::function) script.input = input;
  }
}

screen_scripts::~screen_scripts() = default;

bool screen_scripts::has(const station_id post) const noexcept {
  for (const auto& script : impl_->scripts) {
    if (script.post == post) return true;
  }
  return false;
}

void screen_scripts::observe(const station_id focused) {
  auto& host = *impl_;
  if (focused == host.focused) return;
  if (auto* previous = host.find(host.focused)) previous->operator_table = sol::object();
  host.focused = focused;
  if (auto* current = host.find(focused)) current->operator_table = host.lua.create_table();
}

void screen_scripts::input(const station_id post, const screen_event& event, const cabin_state& state,
                           std::vector<command>& out) {
  auto& host = *impl_;
  auto& script = host.require(post);
  if (!script.input.valid()) return;
  if (post != host.focused) error{}("submarine_coop screen '{}': input without the operator's focus", station_name(post));
  auto& commands = host.commands;
  commands.post = post;
  commands.name = script.name;
  commands.out = &out;
  commands.first = out.size();
  struct reset {
    screen_commands& commands;
    ~reset() { commands.out = nullptr; }
  } guard{commands};
  const auto lua_event = host.lua.create_table_with(
    "x", event.cursor.x, "y", event.cursor.y, "primary", event.primary, "primary_held", event.primary_held,
    "secondary", event.secondary, "dt", event.dt);
  host.call(script, "input", script.input, lua_event, bindings::to_lua(host.lua, make_view(state)),
            host.operator_of(script), host.commands_object);
}

void screen_scripts::draw(const station_id post, screen_painter& painter, const cabin_state& state) {
  auto& host = *impl_;
  auto& script = host.require(post);
  host.ui.painter = &painter;
  host.ui.post = script.name;
  struct reset {
    screen_ui& ui;
    ~reset() { ui.painter = nullptr; }
  } guard{host.ui};
  host.call(script, "draw", script.draw, host.ui_object, bindings::to_lua(host.lua, make_view(state)),
            host.operator_of(script));
}

uint64_t screen_scripts::refusals() const noexcept { return impl_->commands.refusals; }

}
