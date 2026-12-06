#include "devils_engine/playground/visage_overlay.h"
#include "devils_engine/playground/render_resources.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include <devils_engine/utils/core.h>
#include <devils_engine/visage/font.h>
#include <devils_engine/visage/font_resource.h>
#include <devils_engine/visage/system.h>
#include <devils_engine/visage/user_interface.h>

namespace devils_engine::playground {

struct visage_overlay::impl {
  demiurg::resource_handle font;
  std::unique_ptr<visage::system> shared;
  std::unique_ptr<visage::user_interface> ui;
  double smoothed_frame_ms = 0.0;
  size_t detail_count = 0;
};

visage_overlay::visage_overlay(
  render_resources& resources,
  painter::assets_base& assets,
  const std::string_view script_id,
  overlay_description description)
  : state_(std::make_unique<impl>()) {
  state_->font = resources.load_overlay_font(assets);
  auto* font = state_->font.get<visage::font_resource>();
  font->font()->set_texture_id(font->gpu_index);
  state_->shared = std::make_unique<visage::system>(font->font());
  state_->ui = std::make_unique<visage::user_interface>(*state_->shared);

  auto& env = state_->ui->script_env();
  env["playground_title"] = std::move(description.title);
  env["playground_scene"] = std::move(description.scene);
  env["playground_controls"] = std::move(description.controls);
  env["playground_details"] = state_->ui->script_state().create_table();
  env["playground_detail_count"] = 0;

  const auto& source = resources.text(script_id);
  auto result = state_->ui->script_state().safe_script(
    source,
    env,
    sol::script_pass_on_error,
    "@" + std::string(script_id));
  if (!result.valid()) {
    const sol::error err = result;
    utils::error{}("playground Visage overlay could not load '{}': {}", script_id, err.what());
  }
  const sol::object entry = result.return_count() > 0
                              ? result.get<sol::object>()
                              : sol::make_object(state_->ui->script_state(), sol::nil);
  state_->ui->set_entry_point(entry);
}

visage_overlay::~visage_overlay() noexcept = default;
visage_overlay::visage_overlay(visage_overlay&&) noexcept = default;
visage_overlay& visage_overlay::operator=(visage_overlay&&) noexcept = default;

const visage::font_t& visage_overlay::font_metrics() const noexcept {
  return *state_->font.get<visage::font_resource>()->font();
}

uint32_t visage_overlay::font_texture() const noexcept {
  return state_->font.get<visage::font_resource>()->gpu_index;
}

void visage_overlay::set_detail_lines(const std::span<const std::string> lines) {
  if (lines.size() > max_detail_lines) {
    utils::error{}("playground Visage overlay accepts at most {} detail lines, got {}", max_detail_lines, lines.size());
  }

  auto& env = state_->ui->script_env();
  sol::table details = env["playground_details"];
  for (size_t i = 0; i < lines.size(); ++i) {
    details[i + 1] = lines[i];
  }
  for (size_t i = lines.size(); i < state_->detail_count; ++i) {
    details[i + 1] = sol::nil;
  }
  state_->detail_count = lines.size();
  env["playground_detail_count"] = state_->detail_count;
}

void visage_overlay::set_number(const std::string_view name, const double value) {
  state_->ui->script_env()[std::string(name)] = value;
}

double visage_overlay::number(const std::string_view name, const double fallback) const {
  const sol::object value = state_->ui->script_env()[std::string(name)];
  return value.valid() && value.is<double>() ? value.as<double>() : fallback;
}

void visage_overlay::set_boolean(const std::string_view name, const bool value) {
  state_->ui->script_env()[std::string(name)] = value;
}

bool visage_overlay::boolean(const std::string_view name, const bool fallback) const {
  const sol::object value = state_->ui->script_env()[std::string(name)];
  return value.valid() && value.is<bool>() ? value.as<bool>() : fallback;
}

bool visage_overlay::update(
  const visage::input_snapshot_t& input,
  const uint64_t frame_delta_us,
  const uint64_t timestamp_us) {
  const double frame_ms = std::max(double(frame_delta_us) / 1000.0, 0.001);
  state_->smoothed_frame_ms = state_->smoothed_frame_ms == 0.0
                                ? frame_ms
                                : state_->smoothed_frame_ms * 0.9 + frame_ms * 0.1;
  state_->ui->set_env_number("playground_frame_ms", state_->smoothed_frame_ms);
  state_->ui->set_env_number("playground_fps", 1000.0 / state_->smoothed_frame_ms);

  state_->ui->input(input);
  if (!state_->ui->update(size_t(frame_delta_us), size_t(timestamp_us), timestamp_us ^ 0x9e3779b97f4a7c15ull)) {
    return false;
  }
  return state_->ui->convert();
}

bool visage_overlay::update(const uint64_t frame_delta_us, const uint64_t timestamp_us) {
  return update(visage::input_snapshot_t{}, frame_delta_us, timestamp_us);
}

bool visage_overlay::update_pointer(
  const float mouse_x,
  const float mouse_y,
  const bool mouse_left,
  const uint64_t frame_delta_us,
  const uint64_t timestamp_us) {
  visage::input_snapshot_t input{};
  input.mouse_x = mouse_x;
  input.mouse_y = mouse_y;
  input.mouse_left = mouse_left;
  return update(input, frame_delta_us, timestamp_us);
}

std::span<const uint8_t> visage_overlay::vertices() const noexcept {
  return state_->ui->vertices();
}

std::span<const uint8_t> visage_overlay::indices() const noexcept {
  return state_->ui->indices();
}

std::span<const visage::gui_draw_command_t> visage_overlay::commands() const noexcept {
  return state_->ui->commands();
}

} // namespace devils_engine::playground
