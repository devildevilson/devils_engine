#ifndef DEVILS_ENGINE_PLAYGROUND_VISAGE_OVERLAY_H
#define DEVILS_ENGINE_PLAYGROUND_VISAGE_OVERLAY_H

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>

#include <devils_engine/visage/render_output.h>

namespace devils_engine::visage {
struct font_t;
struct input_snapshot_t;
}

namespace devils_engine::painter {
struct assets_base;
}

namespace devils_engine::playground {

class render_resources;

struct overlay_description {
  std::string title;
  std::string scene;
  std::string controls;
};

// Small Visage shell shared by graphical playgrounds. The default update overload remains non-interactive;
// a lab may explicitly provide an input snapshot and exchange a bounded set of host-owned environment values.
// The playground host remains responsible for uploading the produced POD buffers through Painter.
class visage_overlay {
public:
  static constexpr size_t max_detail_lines = 14;

  visage_overlay(render_resources& resources, painter::assets_base& assets, std::string_view script_id,
                 overlay_description description);
  ~visage_overlay() noexcept;
  visage_overlay(visage_overlay&&) noexcept;
  visage_overlay& operator=(visage_overlay&&) noexcept;
  visage_overlay(const visage_overlay&) = delete;
  visage_overlay& operator=(const visage_overlay&) = delete;

  // World-space MSDF fixtures share the overlay's resource and texture slot.
  const visage::font_t& font_metrics() const noexcept;
  uint32_t font_texture() const noexcept;
  // Optional lab-owned diagnostic rows rendered below the common scene/controls/frame meter.
  // At most max_detail_lines rows; hosts paginate longer lists. Strings are copied into
  // the overlay's Lua environment and may be replaced every frame.
  void set_detail_lines(std::span<const std::string> lines);
  void set_number(std::string_view name, double value);
  double number(std::string_view name, double fallback) const;
  void set_boolean(std::string_view name, bool value);
  bool boolean(std::string_view name, bool fallback) const;
  bool update(uint64_t frame_delta_us, uint64_t timestamp_us);
  bool update(
    const visage::input_snapshot_t& input,
    uint64_t frame_delta_us,
    uint64_t timestamp_us);
  bool update_pointer(
    float mouse_x,
    float mouse_y,
    bool mouse_left,
    uint64_t frame_delta_us,
    uint64_t timestamp_us);

  std::span<const uint8_t> vertices() const noexcept;
  std::span<const uint8_t> indices() const noexcept;
  std::span<const visage::gui_draw_command_t> commands() const noexcept;

private:
  struct impl;
  std::unique_ptr<impl> state_;
};

} // namespace devils_engine::playground

#endif
