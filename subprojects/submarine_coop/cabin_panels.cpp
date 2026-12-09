#include "cabin_panels.h"

#include <cmath>
#include <numbers>
#include <format>
#include <optional>
#include <tuple>
#include <utility>

#include <glm/geometric.hpp>

#include "devils_engine/bindings/critical_error.h"
#include "devils_engine/bindings/data_conversion.h"
#include "devils_engine/playground/resource_session.h"
#include "devils_engine/utils/error.h"
#include "devils_engine/visage/header.h"
#include "devils_engine/visage/render_output.h"
#include "interior_station.h"

namespace submarine_coop::interior {

namespace visage = devils_engine::visage;

// The copy of the boat a script sees. Lists count from 1 as in Lua; 0 means none. Positions are world metres.
struct view_point {
  double x, y, z;
};
struct view_motion {
  double forward_speed;
  double vertical_speed;
  double heading;
  view_point position;
};
struct view_helm {
  std::string mode; // manual, holding or cruising.
  bool automatic;
  double thrust;
  double vertical;
  double ordered_course; // The course the helm steers to now.
  view_point target;
  double command_thrust; // The thrust the helm commands this tick, with the autopilot.
  bool coast;
};
struct view_power {
  bool engines; // The engine switch.
  bool reactor; // The plant: without it nothing runs, whatever the switch.
};
struct view_mark {
  std::string name;
  view_point position;
};
struct view_sonar {
  bool active;
  int64_t scale;
  std::vector<double> ranges;
  std::optional<view_mark> mark;
  std::optional<double> target_y;
  bool destination; // A mark with a depth: cruise can go there.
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
  bool mark; // A mark sent from the radio waits for the captain.
};
struct view_locker {
  int64_t selected;
  std::vector<int64_t> stock;
};
struct view_dock {
  std::string status; // far, align, slow_down, ready, capturing or berthed.
  double distance;
};
struct view_airlock {
  double hatch_opening;
  std::optional<view_dock> docking;
};
struct view_crew {
  std::vector<int64_t> pockets;
  std::string aimed_at; // The post the local player looks at, "" for none.
  int64_t suit;         // The worn suit, a number in `suits`; 0 without a suit.
};
struct screen_view {
  int64_t tick;
  view_motion motion;
  view_helm helm;
  view_power power;
  view_sonar sonar;
  view_breaker breaker;
  view_status status;
  view_radio radio;
  view_locker locker;
  view_airlock airlock;
  view_crew crew;
  std::vector<std::string> suits; // The suits the boat's locker holds.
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

view_point point_of(const glm::dvec3 value) { return {value.x, value.y, value.z}; }

std::string_view helm_mode_name(const helm_mode mode) {
  switch (mode) {
    case helm_mode::manual: return "manual";
    case helm_mode::holding: return "holding";
    case helm_mode::cruising: return "cruising";
  }
  error{}("submarine_coop screens: unknown helm mode {}", int(mode));
}

std::string_view dock_status_name(const dock_status status) {
  switch (status) {
    case dock_status::far: return "far";
    case dock_status::align: return "align";
    case dock_status::slow_down: return "slow_down";
    case dock_status::ready: return "ready";
    case dock_status::capturing: return "capturing";
    case dock_status::berthed: return "berthed";
  }
  error{}("submarine_coop screens: unknown dock status {}", int(status));
}

screen_view make_view(const cabin_state& state) {
  const auto& ship = state.ship;
  const auto& motion = state.motion;
  const auto& helm = ship.helm;
  const auto& sonar = ship.sonar;
  const auto command = state.command();
  screen_view view{
    .tick = int64_t(state.tick),
    .motion = {motion.forward_speed, motion.vertical_speed, motion.heading, point_of(motion.position)},
    .helm = {std::string(helm_mode_name(helm.mode)), helm.automatic(), helm.thrust, helm.vertical,
             ordered_course(helm, motion), point_of(helm.target_position), command.thrust, command.coast},
    .power = {ship.power.engines, ship.power.reactor},
    .sonar = {sonar.active, int64_t(sonar.scale) + 1, {}, std::nullopt, sonar.target_y,
              sonar.destination().has_value()},
    .breaker = {},
    .status = {ship.status.module + 1, ship.status.faults_only},
    .radio = {motion.preview_contacts, int64_t(ship.radio.selected) + 1, {}, ship.radio.mark.has_value()},
    .locker = {int64_t(ship.locker.slot) + 1, {}},
    .airlock = {ship.airlock.hatch_opening, std::nullopt},
    .crew = {{}, state.crew.aimed_at == station_id::none ? std::string() : std::string(station_name(state.crew.aimed_at)),
             state.crew.suit ? int64_t(*state.crew.suit) + 1 : 0},
    .suits = state.suits};
  for (const auto range : sonar_ranges) view.sonar.ranges.push_back(range);
  if (sonar.mark) view.sonar.mark = view_mark{std::string(sonar.mark->name), point_of(sonar.mark->position)};
  if (const auto& dock = ship.airlock.docking)
    view.airlock.docking = view_dock{std::string(dock_status_name(dock->status)), dock->distance};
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

// An absent value of the view is nil to the script: the data conversion marks it with an explicit null, which Lua
// reads as true. Object tables lose their null fields; the view has no optional elements in arrays.
void drop_nulls(lua_State* L, const int index) {
  const int table = lua_absindex(L, index);
  if (bindings::data_table_type(L, table) != bindings::data_table_kind::object) return;
  std::vector<std::string> absent;
  lua_pushnil(L);
  while (lua_next(L, table) != 0) {
    if (bindings::is_data_null(L, -1)) absent.emplace_back(lua_tostring(L, -2));
    else if (lua_istable(L, -1)) drop_nulls(L, -1);
    lua_pop(L, 1);
  }
  for (const auto& key : absent) {
    lua_pushnil(L);
    lua_setfield(L, table, key.c_str());
  }
}

sol::object screen_view_object(sol::state& lua, const cabin_state& state) {
  const auto view = bindings::to_lua(lua, make_view(state));
  view.push(lua.lua_state());
  drop_nulls(lua.lua_state(), -1);
  lua_pop(lua.lua_state(), 1);
  return view;
}

// `cmd` of draw: the closed vocabulary of the post with a budget per draw. It exists only for the operator.
class screen_commands {
public:
  station_id post = station_id::none;
  std::string_view name;
  std::vector<command>* out = nullptr;
  size_t first = 0;
  uint32_t limit = 0;
  uint64_t refusals = 0;

  std::tuple<bool, sol::optional<std::string>> send(const std::string_view verb_text, const sol::variadic_args args) {
    if (out == nullptr) error{}("submarine_coop screen '{}': cmd is used outside the operator's draw", name);
    const auto what = verb_by_name(verb_text);
    if (!what) return refuse(std::format("unknown command '{}'", verb_text));
    if (!allowed(post, *what)) return refuse(std::format("'{}' is not offered by this post", verb_text));
    const auto& schema = schema_of(*what);
    if (schema.argument == verb_argument::flag) {
      if (args.size() != 1 || args[0].get_type() != sol::type::boolean)
        return refuse(std::format("'{}' takes one boolean, the wanted switch position", verb_text));
      command order{post, *what, args[0].as<bool>() ? 1 : 0};
      for (size_t i = first; i < out->size(); ++i) {
        if ((*out)[i].what == *what) {
          (*out)[i] = order;
          return {true, sol::nullopt};
        }
      }
      if (out->size() - first >= limit) return refuse(std::format("the budget of {} commands per draw is spent", limit));
      out->push_back(order);
      return {true, sol::nullopt};
    }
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
        case verb_argument::none: case verb_argument::flag: break;
      }
    }
    // A setpoint sent again within one draw replaces the earlier value and costs nothing more.
    if (schema.argument == verb_argument::number || schema.argument == verb_argument::point) {
      for (size_t i = first; i < out->size(); ++i) {
        if ((*out)[i].what == *what) {
          (*out)[i] = order;
          return {true, sol::nullopt};
        }
      }
    }
    if (out->size() - first >= limit) return refuse(std::format("the budget of {} commands per draw is spent", limit));
    out->push_back(order);
    return {true, sol::nullopt};
  }

private:
  std::tuple<bool, sol::optional<std::string>> refuse(std::string reason) {
    ++refusals;
    return {false, std::move(reason)};
  }
};

float headless_width(nk_handle, const float height, const char*, const int length) { return float(length) * height * .5f; }

void headless_query(nk_handle, const float height, nk_user_font_glyph* glyph, nk_rune, nk_rune) {
  glyph->uv[0] = nk_vec2(0, 0);
  glyph->uv[1] = nk_vec2(1, 1);
  glyph->offset = nk_vec2(0, 0);
  glyph->width = height * .5f;
  glyph->height = height;
  glyph->xadvance = height * .5f;
}

nk_user_font make_headless_font() {
  nk_user_font font{};
  font.height = 18;
  font.width = &headless_width;
  font.query = &headless_query;
  return font;
}

sonar_view sonar_view_of(const std::string_view name) {
  if (name == "plan") return sonar_view::plan;
  if (name == "profile") return sonar_view::profile;
  error{}("submarine_coop screens: sonar view '{}' is neither 'plan' nor 'profile'", name);
}

// `cabin` of the panels' environment: the console layout and the sonar geometry of the boat being drawn. The
// geometry is one implementation, shared with the sonar picture, the C++ input of the replays and the checks.
class cabin_host {
public:
  const cabin_state* drawing = nullptr; // The state of the draw in progress.
  bool sonar_ready = false; // The renderer has sonar pictures for this frame.

  void install(visage::world_panels& panels) {
    auto cabin = panels.script_env().create_named("cabin");
    cabin.set_function("layout", &cabin_host::layout, this);
    cabin.set_function("sonar_point", &cabin_host::sonar_point_of, this);
    cabin.set_function("sonar_position", &cabin_host::sonar_position_of, this);
    cabin.set_function("sonar_course", &cabin_host::sonar_course_of, this);
    cabin.set_function("sonar_height_offset", &cabin_host::height_offset, this);
    cabin.set_function("plan_offset", &cabin_host::plan_offset, this);
    cabin.set_function("manual_lift_y", &cabin_host::lift_y, this);
    cabin.set_function("degrees", &cabin_host::degrees, this);
    cabin.set_function("sonar_image", &cabin_host::sonar_image, this);
    panels_ = &panels;
    lua_ = &panels.script_state();
  }

  void reset() { layout_ = sol::object(); }

private:
  const cabin_state& state(const std::string_view what) const {
    if (drawing == nullptr) error{}("submarine_coop screens: cabin.{} is called outside a draw", what);
    return *drawing;
  }

  sol::table rect_table(const rect value) const {
    return lua_->create_table_with("x", value.x, "y", value.y, "w", value.w, "h", value.h);
  }

  // The console layout (layouts/captain.tavl) with the sonar areas and openings, built once; read-only, since every
  // panel gets the same table.
  sol::object layout() {
    if (layout_.valid() && layout_ != sol::lua_nil) return layout_;
    const auto& console = layout::console();
    auto& lua = *lua_;
    auto table = lua.create_table();
    table["aspect"] = console.aspect;
    table["course_hold_ticks"] = console.course_hold_ticks;
    table["sonar_rim"] = console.sonar_rim;
    table["sonar_frame_overhang"] = console.sonar_frame_overhang;
    for (const auto& [name, value] : {std::pair{"sonar_plan", console.sonar_plan}, std::pair{"sonar_profile", console.sonar_profile},
                                      std::pair{"sonar_switch", console.sonar_switch}, std::pair{"auto_switch", console.auto_switch},
                                      std::pair{"reset_thrust", console.reset_thrust}, std::pair{"cruise", console.cruise},
                                      std::pair{"forward_scope", console.forward_scope}, std::pair{"port_mark", console.port_mark},
                                      std::pair{"dock", console.dock}, std::pair{"radio_target", console.radio_target},
                                      std::pair{"thrust", console.thrust}, std::pair{"depth_track", console.depth_track},
                                      std::pair{"depth_control", console.depth_control}})
      table[name] = rect_table(value);
    auto ranges = lua.create_table();
    for (size_t i = 0; i < console.range_buttons.size(); ++i) ranges[i + 1] = rect_table(console.range_buttons[i]);
    table["range_buttons"] = ranges;
    auto sonar = lua.create_table();
    for (const auto view : sonar_views) {
      sonar[view == sonar_view::plan ? "plan" : "profile"] =
        lua.create_table_with("area", rect_table(sonar_area(view)), "opening", rect_table(sonar_opening(view)));
    }
    table["sonar"] = sonar;
    layout_ = panels_->read_only(table);
    return layout_;
  }

  std::tuple<float, float> sonar_point_of(const std::string_view view, const double x, const double y, const double z) const {
    const auto& at = state("sonar_point");
    const auto point = sonar_point(sonar_view_of(view), {x, y, z}, at.motion, at.ship.sonar.range());
    return {point.x, point.y};
  }
  std::tuple<double, double, double> sonar_position_of(const std::string_view view, const float u, const float v) const {
    const auto& at = state("sonar_position");
    const auto position = sonar_position(sonar_view_of(view), {u, v}, at.motion, at.ship.sonar.range());
    return {position.x, position.y, position.z};
  }
  float sonar_course_of(const float u, const float v) const {
    const auto& at = state("sonar_course");
    return sonar_course({u, v}, at.motion, at.ship.sonar.range());
  }
  double height_offset(const float y) const { return sonar_height_offset(y, state("sonar_height_offset").ship.sonar.range()); }
  std::tuple<double, double> plan_offset(const double x, const double y, const double z) const {
    const auto offset = sonar_plan_offset({x, y, z}, state("plan_offset").motion);
    return {offset.x, offset.y};
  }
  float lift_y(const float thrust) const { return layout::manual_lift_y(thrust); }
  // Compass degrees 0..359 of a heading, 000 = world +X, as the C++ screens rounded it (in float).
  int degrees(const float radians) const {
    // NaN, inf or a value past long in lround is not a heading.
    if (!(std::abs(radians) <= 1e6f)) error{}("submarine_coop screens: cabin.degrees({}) needs a heading within 1e6 rad", radians);
    constexpr float turn = 2 * std::numbers::pi_v<float>;
    return (int(std::lround(radians * 360 / turn)) % 360 + 360) % 360;
  }
  // The texture of the boat's sonar picture, nothing while the renderer has none.
  std::optional<uint32_t> sonar_image(const std::string_view view) const {
    if (!sonar_ready) return std::nullopt;
    return visage::tex_id::pack(visage::gui_draw_mode::image, uint32_t(sonar_view_of(view)));
  }

  visage::world_panels* panels_ = nullptr;
  sol::state* lua_ = nullptr;
  sol::object layout_;
};

} // namespace

std::array<visage::world_ui_face, cabin_face_count> headless_faces() {
  static const nk_user_font font = make_headless_font();
  std::array<visage::world_ui_face, cabin_face_count> faces;
  faces.fill({&font, .5f});
  return faces;
}

struct cabin_panels::impl {
  struct post_script {
    station_id post;
    visage::world_panels::script_id id;
  };

  visage::system shared{nullptr};
  visage::world_panels panels;
  std::vector<post_script> scripts;
  screen_commands commands;
  sol::object commands_object;
  station_id focused = station_id::none;
  sol::object operator_table;
  cabin_host cabin;

  impl(const std::span<const visage::world_ui_face> faces, const visage::world_ui_options options,
       const screen_settings& settings)
    : panels(shared, faces, options,
             {.on_error = visage::panel_settings::failure::critical,
              .budget = {.lua_instruction_limit = settings.instructions_per_call, .lua_wall_time_us = 0}}) {
    auto& lua = panels.script_state();
    lua.new_usertype<screen_commands>("screen_commands", sol::no_constructor, "send", &screen_commands::send);
    commands_object = sol::make_object(lua, &commands);
    commands.limit = settings.commands_per_input;
    cabin.install(panels);
    // The style module draws the panel's frame itself, edge to edge.
    panels.batch().context().style.window.padding = nk_vec2(0, 0);
  }

  ~impl() {
    // Drop references before the panels and the state close.
    cabin.reset();
    operator_table = sol::object();
    commands_object = sol::object();
  }

  const post_script* find(const station_id post) const {
    for (const auto& script : scripts) {
      if (script.post == post) return &script;
    }
    return nullptr;
  }
};

cabin_panels::cabin_panels(const std::span<const visage::world_ui_face> faces,
                           const std::span<const devils_engine::demiurg::resource_handle> face_names,
                           const visage::world_ui_options options, const cabin_sources& sources)
  : impl_(std::make_unique<impl>(faces, options, sources.settings)) {
  auto& host = *impl_;
  if (sources.resources == nullptr) error{}("submarine_coop screens: the cabin's sources come without their registry");
  if (face_names.size() != faces.size() || face_names.empty())
    error{}("submarine_coop screens: {} fonts named for {} faces", face_names.size(), faces.size());
  // Modules (require) come from the cabin module, fonts (request) from the registry of the named faces.
  host.panels.use_resources(&sources.resources->registry(), face_names.front().system);
  for (size_t face = 0; face < face_names.size(); ++face) {
    if (face_names[face].system != face_names.front().system)
      error{}("submarine_coop screens: font of face {} comes from another registry", face);
    host.panels.name_face(uint32_t(face), face_names[face]);
  }
  // The operator's press at a post (the left button of the panel pointer, see begin) is the scripts' action click.
  host.panels.name_action("click", visage::world_ui_button::left);
  for (const auto& source : sources.screens) {
    if (source.post == station_id::none || host.find(source.post) != nullptr)
      error{}("submarine_coop screens: script {} names post '{}' that is absent or already scripted", source.name,
              station_name(source.post));
    host.scripts.push_back({source.post, host.panels.load("@" + source.name, source.text)});
  }
}

cabin_panels::~cabin_panels() = default;

visage::world_panels& cabin_panels::panels() noexcept { return impl_->panels; }

bool cabin_panels::has(const station_id post) const noexcept { return impl_->find(post) != nullptr; }

std::vector<station_id> cabin_panels::scripted() const {
  std::vector<station_id> out;
  for (const auto& script : impl_->scripts) out.push_back(script.post);
  return out;
}

void cabin_panels::begin(const station_id focused, const std::optional<visage::world_ui_pointer>& pointer) {
  auto& host = *impl_;
  if (focused != host.focused) {
    host.focused = focused;
    host.operator_table = has(focused) ? sol::object(host.panels.script_state().create_table()) : sol::object();
  }
  host.panels.begin(pointer);
}

bool cabin_panels::draw(const station_id post, const glm::vec2 size_px, const visage::world_ui_transform& placement,
                        const cabin_state& state, const bool focused, std::vector<command>& out) {
  auto& host = *impl_;
  const auto* script = host.find(post);
  if (script == nullptr) error{}("submarine_coop screens: post '{}' has no screen script", station_name(post));
  if (focused && post != host.focused)
    error{}("submarine_coop screen '{}': drawn as focused while the operator is at '{}'", station_name(post),
            station_name(host.focused));
  auto& lua = host.panels.script_state();
  const auto view = screen_view_object(lua, state);
  host.cabin.drawing = &state;
  struct forget {
    cabin_host& cabin;
    ~forget() { cabin.drawing = nullptr; }
  } forget_state{host.cabin};
  if (!focused) {
    return host.panels.draw(station_name(post), size_px, placement, script->id, false, view, sol::lua_nil, sol::lua_nil);
  }
  auto& commands = host.commands;
  commands.post = post;
  commands.name = station_name(post);
  commands.out = &out;
  commands.first = out.size();
  struct reset {
    screen_commands& commands;
    ~reset() { commands.out = nullptr; }
  } guard{commands};
  return host.panels.draw(station_name(post), size_px, placement, script->id, true, view, host.operator_table,
                          host.commands_object);
}

uint64_t cabin_panels::refusals() const noexcept { return impl_->commands.refusals; }

void cabin_panels::set_sonar_ready(const bool ready) noexcept { impl_->cabin.sonar_ready = ready; }

glm::vec2 panel_size(const surface& face, const float height) {
  return {std::round(height * glm::length(face.across) / glm::length(face.down)), height};
}

float post_panel_height(const station_id post) { return post == station_id::captain ? 3 * panel_height : panel_height; }

void draw_operator_frame(cabin_panels& panels, console& desk, const cabin_state& state) {
  for (int frame = 0; frame < 3; ++frame) {
    const auto hands = desk.take_pointer();
    if (!hands) {
      panels.begin(station_id::none, std::nullopt);
      return;
    }
    const auto& face = station_surface(hands->post);
    const auto size = panel_size(face, post_panel_height(hands->post));
    panels.begin(hands->post, visage::world_ui_pointer{hands->cursor * size, hands->left, hands->right});
    std::vector<command> out;
    panels.draw(hands->post, size, visage::place_on_surface(face, size), state, true, out);
    desk.submit(hands->post, out);
    if (!desk.frame_pending()) return;
  }
}

}
