#include "interior_screens.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <format>
#include <numbers>
#include <optional>
#include <span>
#include <vector>

#include <glm/geometric.hpp>
#include <glm/vec4.hpp>

#include "devils_engine/painter/assets_base.h"
#include "devils_engine/painter/graphics_base.h"
#include "devils_engine/painter/vulkan_header.h"
#include "devils_engine/playground/render_resources.h"
#include "devils_engine/utils/error.h"
#include "devils_engine/visage/font.h"
#include "devils_engine/visage/font_resource.h"
#include "devils_engine/visage/header.h"
#include "devils_engine/visage/render_output.h"

#include "console.h"
#include "sonar.h"

namespace submarine_coop::interior {
namespace {

namespace painter = devils_engine::painter;
namespace visage = devils_engine::visage;
namespace pg = devils_engine::playground;
using devils_engine::utils::error;

constexpr uint32_t ink = 0xdceee6;
constexpr uint32_t dim = 0x93acae;
constexpr uint32_t mint = 0x9de6c7;
constexpr uint32_t amber = 0xf4c171;
constexpr uint32_t panel = 0x101d24;
constexpr uint32_t tile = 0x1f353e;
constexpr uint32_t selected = 0x355760;
constexpr float turn = 2 * std::numbers::pi_v<float>;
constexpr float canvas_height = 240;
constexpr int max_font_size = 48;
using font_sizes = std::array<nk_user_font, max_font_size + 1>;
constexpr std::array<std::string_view, 3> modules{"SWITCH", "RELAY", "TERMINAL"};
constexpr std::array<std::string_view, 4> faults{"ARC", "BURNT", "FIRE", "OK"};
constexpr std::array<uint32_t, 4> fault_colours{0x9bdfee, 0xccaa84, 0xff9473, mint};

nk_color colour(const uint32_t rgb) { return nk_rgb((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255); }
// Compass 000 is world +X and 090 is world +Z, as in frame.h.
int heading_degrees(const float radians) { return (int(std::lround(radians * 360 / turn)) % 360 + 360) % 360; }

enum class align { left, centre, right };

struct canvas {
  nk_command_buffer* commands;
  const font_sizes& fonts;
  float offset;
  float width;
  bool sonar_ready;

  struct nk_rect pixels(const rect area) const {
    return nk_rect(offset + area.x * width, area.y * canvas_height, area.w * width, area.h * canvas_height);
  }

  void fill(const rect area, const uint32_t paint, const float radius = 0) const {
    const float x = std::clamp(area.x, 0.0f, 1.0f);
    const float y = std::clamp(area.y, 0.0f, 1.0f);
    const float w = std::clamp(area.x + area.w, x, 1.0f) - x;
    const float h = std::clamp(area.y + area.h, y, 1.0f) - y;
    if (w > 0 && h > 0) nk_fill_rect(commands, pixels({x, y, w, h}), radius, colour(paint));
  }

  void line(const glm::vec2 a, const glm::vec2 b, const uint32_t paint, const float weight = 2) const {
    nk_stroke_line(commands, offset + a.x * width, a.y * canvas_height,
                   offset + b.x * width, b.y * canvas_height, weight, colour(paint));
  }

  void disc(const glm::vec2 centre, const float radius, const uint32_t paint) const {
    const float x = radius / width;
    const float y = radius / canvas_height;
    nk_fill_circle(commands, pixels({centre.x - x, centre.y - y, x * 2, y * 2}), colour(paint));
  }

  void text(const rect area, const std::string_view value, const int preferred, const uint32_t paint = ink,
            const align where = align::left, const float padding = 4) const {
    if (value.empty()) return;
    auto cell = pixels(area);
    cell.x += padding;
    cell.w -= 2 * padding;
    if (cell.w <= 2 || cell.h <= 4) return;
    const auto& base = fonts[size_t(preferred)];
    const int count = int(value.size());
    const float width_at_base = base.width(base.userdata, base.height, value.data(), count);
    // Leave room for glyph bearings and Nuklear's integer command coordinates.
    const float scale = std::min({1.0f, (cell.h - 3) / base.height, (cell.w - 2) / std::max(1.0f, width_at_base)});
    const int size = std::max(1, int(base.height * scale));
    const auto& font = fonts[size_t(size)];
    const float text_width = font.width(font.userdata, font.height, value.data(), count);
    if (where == align::centre) cell.x += std::max(0.0f, (cell.w - text_width) * .5f);
    if (where == align::right) cell.x += std::max(0.0f, cell.w - text_width - 2);
    cell.w = std::ceil(text_width) + 1;
    // The atlas's capital letters sit below the midpoint of Nuklear's text box.
    cell.y += cell.h * .5f - font.height * .69f;
    cell.h = font.height;
    nk_draw_text(commands, cell, value.data(), count, &font, nk_rgba(0, 0, 0, 0), colour(paint));
  }

  void button(const rect area, const std::string_view value, const uint32_t paint = selected, const int size = 27) const {
    fill(area, paint, 4);
    text(area, value, size, ink, align::centre);
  }

  void title(const std::string_view name) const {
    text({.065f, .038f, .87f, .18f}, name, 48);
    fill({.075f, .222f, .85f, .006f}, selected);
  }

  void cursor(const glm::vec2 p) const {
    const float x = 9 / width;
    const float y = 9 / canvas_height;
    fill({p.x - x, p.y - .005f, x * 2, .010f}, amber);
    fill({p.x - 1.2f / width, p.y - y, 2.4f / width, y * 2}, amber);
  }
};

constexpr uint32_t console_black = 0x020805;
constexpr uint32_t phosphor = 0x9cd4a6;
constexpr uint32_t phosphor_dim = 0x60967a;
constexpr uint32_t autopilot_ink = 0x8ed9ff;
constexpr uint32_t engraved_ink = 0xe2d9b8;
constexpr int key_font_size = 6;

void captain_key(const canvas& ui, const rect key, const std::string_view label, const bool selected = false) {
  ui.fill({key.x, key.y + .003f, key.w, key.h + .005f}, 0x050706, 3);
  ui.fill(key, selected ? 0x56665a : 0x41443a, 3);
  ui.fill({key.x + .002f, key.y + .004f, key.w - .004f, key.h - .009f},
          selected ? 0x303e32 : 0x242821, 2);
  ui.line({key.x + .004f, key.y + .004f}, {key.x + key.w - .004f, key.y + .004f}, 0x686a57, 1);
  ui.text({key.x, key.y + .004f, key.w, key.h}, label, key_font_size, 0x0d100a, align::centre, 2);
  ui.text(key, label, key_font_size, engraved_ink, align::centre, 2);
}

void captain_switch(const canvas& ui, const rect sw, const std::string_view left_label, const std::string_view right_label,
                    const bool right) {
  const auto axis = sw.centre();
  const glm::vec2 left_lamp{sw.x + .017f, sw.y + .047f};
  const glm::vec2 right_lamp{sw.x + sw.w - .017f, left_lamp.y};
  ui.fill({sw.x, sw.y + .025f, sw.w, sw.h - .015f}, 0x070a08, 4);
  ui.text({sw.x - .004f, sw.y, .047f, .036f}, left_label, 5, engraved_ink, align::centre, 1);
  ui.text({sw.x + sw.w - .043f, sw.y, .047f, .036f}, right_label, 5, engraved_ink, align::centre, 1);
  ui.disc(left_lamp, 3.4f, 0x3d4e3e);
  ui.disc(right_lamp, 3.4f, 0x665642);
  ui.disc(left_lamp, 2.1f, right ? 0x132016 : 0x82e190);
  ui.disc(right_lamp, 2.1f, right ? 0xffa847 : 0x2b1c0f);
  const glm::vec2 pivot{axis.x, left_lamp.y + .006f};
  const glm::vec2 handle{pivot.x + (right ? .014f : -.014f), pivot.y - .015f};
  ui.disc(pivot, 4.4f, 0x424637);
  ui.disc(pivot, 3.1f, 0x0e120c);
  ui.line(pivot, handle, 0xa19d86, 3);
  ui.disc(handle, 2.5f, 0x6c6a57);
}

using panel_glyph = std::array<uint8_t, 5>;
constexpr std::array<panel_glyph, 10> panel_digits{{
  {0b111, 0b101, 0b101, 0b101, 0b111}, {0b010, 0b110, 0b010, 0b010, 0b111},
  {0b111, 0b001, 0b111, 0b100, 0b111}, {0b111, 0b001, 0b111, 0b001, 0b111},
  {0b101, 0b101, 0b111, 0b001, 0b001}, {0b111, 0b100, 0b111, 0b001, 0b111},
  {0b111, 0b100, 0b111, 0b101, 0b111}, {0b111, 0b001, 0b010, 0b010, 0b010},
  {0b111, 0b101, 0b111, 0b101, 0b111}, {0b111, 0b101, 0b111, 0b001, 0b111}
}};

panel_glyph panel_character(const char ch) {
  if (ch >= '0' && ch <= '9') return panel_digits[size_t(ch - '0')];
  switch (ch) {
    case 'A': return {0b010, 0b101, 0b111, 0b101, 0b101};
    case 'C': return {0b111, 0b100, 0b100, 0b100, 0b111};
    case 'D': return {0b110, 0b101, 0b101, 0b101, 0b110};
    case 'E': return {0b111, 0b100, 0b110, 0b100, 0b111};
    case 'F': return {0b111, 0b100, 0b110, 0b100, 0b100};
    case 'H': return {0b101, 0b101, 0b111, 0b101, 0b101};
    case 'I': return {0b111, 0b010, 0b010, 0b010, 0b111};
    case 'K': return {0b101, 0b101, 0b110, 0b101, 0b101};
    case 'L': return {0b100, 0b100, 0b100, 0b100, 0b111};
    case 'M': return {0b101, 0b111, 0b111, 0b101, 0b101};
    case 'm': return {0, 0, 0b111, 0b111, 0b101};
    case 'N': return {0b101, 0b111, 0b111, 0b111, 0b101};
    case 'O': return {0b111, 0b101, 0b101, 0b101, 0b111};
    case 'P': return {0b111, 0b101, 0b111, 0b100, 0b100};
    case 'R': return {0b111, 0b101, 0b110, 0b101, 0b101};
    case 'S': return {0b111, 0b100, 0b111, 0b001, 0b111};
    case 'T': return {0b111, 0b010, 0b010, 0b010, 0b010};
    case 'U': return {0b101, 0b101, 0b101, 0b101, 0b111};
    case 'V': return {0b101, 0b101, 0b101, 0b101, 0b010};
    case 'W': return {0b101, 0b101, 0b111, 0b111, 0b101};
    case 'X': return {0b101, 0b101, 0b010, 0b101, 0b101};
    case 'Z': return {0b111, 0b001, 0b010, 0b100, 0b111};
    case '+': return {0, 0b010, 0b111, 0b010, 0};
    case '-': return {0, 0, 0b111, 0, 0};
    case '.': return {0, 0, 0, 0, 0b100};
    case '%': return {0b101, 0b001, 0b010, 0b100, 0b101};
    case '/': return {0b001, 0b001, 0b010, 0b100, 0b100};
    default: return {};
  }
}

float panel_text_width(const std::string_view value) {
  return float(value.size()) * 4 - 1 - 2 * float(std::ranges::count(value, '.'));
}

void draw_panel_text(const canvas& ui, const std::string_view value, float left, float top, const uint32_t ink) {
  left = std::round(left);
  top = std::round(top);
  for (const char ch : value) {
    const auto shape = panel_character(ch);
    for (size_t row = 0; row < shape.size(); ++row) {
      for (int col = 0; col < 3; ++col) {
        if ((shape[row] & (0b100 >> col)) != 0)
          nk_fill_rect(ui.commands, nk_rect(left + float(col), top + float(row), 1, 1), 0, colour(ink));
      }
    }
    left += ch == '.' ? 2 : 4;
  }
}

void lcd_value(const canvas& ui, const rect screen, const std::string_view value) {
  constexpr uint32_t lcd_ink = 0x020602;
  ui.fill(screen, 0x090c07, 2);
  ui.fill({screen.x + .003f, screen.y + .005f, screen.w - .006f, screen.h - .010f}, 0x4a6140, 1);
  ui.line({screen.x + .006f, screen.y + .010f}, {screen.x + screen.w - .006f, screen.y + .010f}, 0x637452, 1);
  const auto pane = ui.pixels(screen);
  const float text_width = panel_text_width(value);
  if (text_width > pane.w - 2) {
    ui.text(screen, value, key_font_size, lcd_ink, align::centre, 2);
    return;
  }
  draw_panel_text(ui, value, pane.x + (pane.w - text_width) * .5f, pane.y + (pane.h - 5) * .5f, lcd_ink);
}

void sonar_readout(const canvas& ui, const rect area, const std::string_view value, const uint32_t phosphor,
                   const align where) {
  auto pane = ui.pixels(area);
  const float width = panel_text_width(value);
  constexpr float padding = 3;
  if (width + 2 * padding > pane.w) {
    ui.text(area, value, 6, phosphor, where, padding);
    return;
  }
  if (where == align::right) pane.x += pane.w - width - 2 * padding;
  pane.w = width + 2 * padding;
  nk_fill_rect(ui.commands, pane, 1, nk_rgba(0x06, 0x18, 0x12, 224));
  draw_panel_text(ui, value, pane.x + padding, pane.y + (pane.h - 5) * .5f, phosphor);
}

void draw_thrust_lever(const canvas& ui, const float value, const bool engaged) {
  const auto track = layout::thrust;
  ui.fill(track, 0x242820, 3);
  const float y = track.centre().y;
  const glm::vec2 start{track.x, y};
  const glm::vec2 end{track.x + track.w, y};
  ui.line(start, end, 0x090c07, 5);
  const glm::vec2 normal{0, .018f};
  for (const float fraction : {.0f, .25f, .50f, .75f, 1.0f}) {
    const auto tick = start + (end - start) * fraction;
    ui.line(tick - normal, tick + normal, fraction == .50f ? 0xb5ab79 : 0x666954, 1);
  }
  const auto position = start + (end - start) * (.5f + value * .5f);
  const glm::vec2 half{.007f, .023f};
  ui.fill({position.x - half.x, position.y - half.y, 2 * half.x, 2 * half.y}, 0x0a100c, 2);
  ui.fill({position.x - half.x + .0015f, position.y - half.y, 2 * half.x - .003f, 2 * half.y - .003f},
          engaged ? 0x9c926a : 0x5c6d62, 2);
}

void draw_depth_control(const canvas& ui, const cabin_state& state, const rect opening) {
  const auto& helm = state.ship.helm;
  const bool powered = state.ship.power.engines;
  const auto& motion = state.motion;
  const auto track = layout::depth_track;
  const float range = state.ship.sonar.range();
  const float neutral = layout::manual_lift_y(0);
  const float y = helm.automatic() ? sonar_point(sonar_view::profile, helm.target_position, motion, range).y
                                  : layout::manual_lift_y(helm.vertical);
  const uint32_t colour = !powered ? 0x64736b : helm.automatic() ? autopilot_ink : engraved_ink;
  if (y >= opening.y && y <= opening.y + opening.h) {
    constexpr int dashes = 30;
    const float pitch = opening.w / dashes;
    for (int i = 0; i < dashes; ++i) {
      const float x = opening.x + float(i) * pitch;
      ui.line({x, y}, {x + pitch * .62f, y}, colour, 1);
    }
  }

  ui.fill(layout::depth_control, 0x2a2e24, 3);
  const float x = track.centre().x;
  ui.line({x, track.y}, {x, track.y + track.h}, 0x090c07, 4);
  for (const float tick : {track.y, std::lerp(track.y, neutral, .5f), neutral,
                          std::lerp(neutral, track.y + track.h, .5f), track.y + track.h}) {
    const float length = tick == neutral ? .007f : .004f;
    ui.line({track.x + .003f, tick}, {track.x + .003f + length, tick}, 0x788671, 1);
  }
  const float grip = std::clamp(y, track.y, track.y + track.h);
  ui.fill({track.x + .005f, grip - .009f, track.w - .010f, .021f}, 0x101611, 2);
  ui.fill({track.x + .007f, grip - .008f, track.w - .014f, .015f}, colour, 1);
  ui.line({track.x + .010f, grip}, {track.x + track.w - .010f, grip}, 0x334137, 1);
}

void draw_sonar_plot(const canvas& ui, const cabin_state& state, const operator_state& hands, const sonar_view view) {
  const auto area = sonar_area(view);
  const auto opening = sonar_opening(view);
  const auto& nav = state.ship.sonar;
  const auto& motion = state.motion;
  const auto& helm = state.ship.helm;
  const bool plan = view == sonar_view::plan;
  constexpr float frame = layout::sonar_frame_overhang;
  ui.fill({area.x - frame, area.y - .022f, area.w + 2 * frame, area.h + .044f}, 0x2b2e25, 8);
  ui.fill({area.x - .014f, area.y - .017f, area.w + .028f, area.h + .034f}, 0x10140e, 6);
  ui.fill({area.x - .007f, area.y - .009f, area.w + .014f, area.h + .018f}, 0x040a07, 4);
  for (const float x : {area.x - .010f, area.x + area.w + .010f}) {
    for (const float y : {area.y - .012f, area.y + area.h + .012f}) {
      ui.disc({x, y}, 1.9f, 0x545647);
      ui.line({x - .003f, y + .003f}, {x + .003f, y - .003f}, 0x121510, 1);
    }
  }
  if (ui.sonar_ready) {
    const auto image = nk_image_id(int(visage::tex_id::pack(visage::gui_draw_mode::image, uint32_t(view))));
    nk_draw_image(ui.commands, ui.pixels(area), &image, colour(0xffffff));
  } else {
    ui.fill(area, 0x03100a);
  }
  // The inner frame lies in front of the image and cuts into the outermost texels.
  const float lip = layout::sonar_rim;
  const float face = lip * layout::captain_aspect;
  ui.fill({area.x - lip, area.y - face, area.w + 2 * lip, 2 * face}, 0x1e231a);
  ui.fill({area.x - lip, area.y + area.h - face, area.w + 2 * lip, 2 * face}, 0x292c22);
  ui.fill({area.x - lip, opening.y, 2 * lip, opening.h}, 0x101810);
  ui.fill({opening.x + opening.w, opening.y, 2 * lip, opening.h}, 0x181f16);
  const float top = opening.y + .014f;
  const float bottom = opening.y + opening.h - .014f;
  const float left = opening.x + .011f;
  const float right = opening.x + opening.w - .011f;
  constexpr float row = .035f;
  if (plan) {
    const auto offsets = [](const std::string_view label, const glm::dvec2 offset) {
      return std::format("{}  X {:+.1f}  Z {:+.1f} m", label, offset.x, offset.y);
    };
    if (nav.mark) {
      const auto label = nav.mark->name == "PORT" ? "PORT" : "MARK";
      sonar_readout(ui, {left, bottom - 2 * row, right - left, row},
                    offsets(label, sonar_plan_offset(nav.mark->position, motion)), amber, align::left);
    }
    if (helm.automatic()) {
      sonar_readout(ui, {left, bottom - row, right - left, row},
                    offsets("SET", sonar_plan_offset(helm.target_position, motion)), autopilot_ink, align::left);
    }
    if (opening.contains(hands.cursor)) {
      const float course = hands.plan_press ? hands.plan_press->course : sonar_course(hands.cursor, motion, nav.range());
      const bool ready = hands.plan_press && hands.plan_press->ticks >= layout::course_hold_ticks;
      const auto message = ready ? "RELEASE TO SET" : hands.plan_press ? "HOLD TO SET" : "PREVIEW";
      sonar_readout(ui, {left, top, right - left, row},
                    std::format("{}  {:03d}", message, heading_degrees(course)), ready ? amber : phosphor, align::right);
    }
  } else {
    draw_depth_control(ui, state, opening);
    if (nav.target_y) {
      sonar_readout(ui, {left, top, right - left, row}, std::format("MARK {:.1f} m", -*nav.target_y), amber, align::right);
    }
    const float lift = helm.vertical;
    const auto depth_label = helm.automatic() ? std::format("DEPTH SET {:.1f} m", -helm.target_position.y) :
      std::format("{} {:.0f}%", lift > 0 ? "RISE" : lift < 0 ? "DIVE" : "LIFT", std::abs(lift) * 100);
    sonar_readout(ui, {left, top + row, right - left, row}, depth_label,
                  helm.automatic() ? autopilot_ink : engraved_ink, align::right);
  }
}

void draw_helm(const canvas& ui, const cabin_state& state, const operator_state& hands) {
  const auto& helm = state.ship.helm;
  const bool powered = state.ship.power.engines;
  const auto& motion = state.motion;
  const auto& nav = state.ship.sonar;
  const auto command = state.command();
  ui.fill({0, 0, 1, 1}, 0x10110c);

  captain_switch(ui, layout::sonar_switch, "PASS", "ACT", nav.active);
  const rect course{.141f, .013f, .165f, .051f};
  lcd_value(ui, course, std::format("{:03d} / {:03d}", heading_degrees(motion.heading), heading_degrees(ordered_course(helm, motion))));
  ui.text({.142f, .065f, .067f, .036f}, "ACTUAL", 6, engraved_ink, align::centre, 1);
  ui.text({course.centre().x - .01f, .065f, .020f, .036f}, "/", 6, engraved_ink, align::centre, 1);
  ui.text({.238f, .065f, .067f, .036f}, "SET", 6, engraved_ink, align::centre, 1);
  const auto metric = [&](const float x, const float width, const char* label, const std::string& value) {
    lcd_value(ui, {x, .013f, width, .051f}, value);
    ui.text({x, .065f, width, .036f}, label, 6, engraved_ink, align::centre, 1);
  };
  metric(.317f, .079f, "FORWARD", std::format("{:+.1f}", motion.forward_speed));
  metric(.403f, .079f, "VERTICAL", std::format("{:+.1f}", motion.vertical_speed));
  metric(.489f, .056f, "X", std::format("{:.1f}", motion.position.x));
  metric(.552f, .056f, "Z", std::format("{:.1f}", motion.position.z));
  metric(.615f, .050f, "DEPTH", std::format("{:.1f}", -motion.position.y));
  ui.text({.670f, .009f, .309f, .031f}, "SONAR SCALE", 7, engraved_ink, align::centre);
  for (size_t i = 0; i < sonar_ranges.size(); ++i) {
    captain_key(ui, layout::range_buttons[i], std::format("{:.0f} m", sonar_ranges[i]), nav.scale == i);
  }

  for (const auto view : sonar_views) draw_sonar_plot(ui, state, hands, view);
  const auto caption = [&](const rect face, const std::string_view label) {
    ui.text({face.x, .836f, face.w, .036f}, label, 6, engraved_ink, align::centre, 1);
  };
  caption(layout::sonar_plan, "PLAN VIEW");
  caption(layout::sonar_profile, "PROFILE VIEW");
  ui.text({.935f, .836f, .065f, .036f}, helm.automatic() ? "DEPTH" : "LIFT", 6, engraved_ink, align::centre, 1);

  captain_switch(ui, layout::auto_switch, "MAN", "AUTO", helm.automatic());
  captain_key(ui, layout::reset_thrust, "HEAVETO");
  const auto mode = !powered ? "ERROR" : helm.mode == helm_mode::holding ? "STILL"
                  : helm.mode == helm_mode::cruising ? "CRUISE" : command.coast ? "DRIFT" : "MANUAL";
  lcd_value(ui, {layout::cruise.x, .883f, layout::cruise.w, .036f}, mode);
  const bool ready = nav.destination().has_value() && helm.automatic() && powered;
  captain_key(ui, layout::cruise, "CRUISE", ready);
  ui.text({.358f, .889f, .097f, .040f}, "EXIT  ESC / S", key_font_size, engraved_ink, align::centre, 1);
  captain_key(ui, layout::forward_scope, "PERISCOPE");
  if (state.ship.radio.mark) captain_key(ui, layout::radio_target, "RADIO");

  if (state.ship.airlock.docking) {
    const auto dock = *state.ship.airlock.docking;
    const bool latched = dock.status == dock_status::berthed;
    const bool ready = dock.status == dock_status::ready;
    captain_key(ui, layout::port_mark, "PORT");
    captain_key(ui, layout::dock, latched ? "UNDOCK" : "DOCK", latched || ready);
    const auto label = latched ? "LATCHED" : ready ? "READY" : dock.status == dock_status::capturing ? "CAPTURE" :
                       dock.status == dock_status::align ? "ALIGN" : dock.status == dock_status::slow_down ? "SLOW" :
                       std::format("{:.1f} m", dock.distance);
    ui.text({layout::dock.x, .883f, layout::dock.w, .036f}, label, key_font_size, engraved_ink, align::centre, 1);
  }

  const bool manual_thrust = !helm.automatic() && powered;
  draw_thrust_lever(ui, command.thrust, manual_thrust);
  ui.text({.477f, .889f, .072f, .037f}, "ASTERN", 6, engraved_ink, align::left, 1);
  ui.text({layout::thrust.centre().x - .045f, .889f, .090f, .037f}, std::format("{:+.0f}%", command.thrust * 100),
          6, engraved_ink, align::centre, 1);
  ui.text({layout::thrust.x + layout::thrust.w - .072f, .889f, .072f, .037f}, "AHEAD", 6, engraved_ink, align::right, 1);
}

void draw_airlock(const canvas& ui, const cabin_state& state, const operator_state&) {
  const bool ready = state.ship.airlock.hatch_opening == 1;
  ui.text({.10f, .16f, .61f, .68f}, "AIRLOCK", 48, engraved_ink, align::centre);
  ui.disc({.85f, .5f}, 27, ready ? mint : amber);
}

void draw_engineering(const canvas& ui, const cabin_state& state, const operator_state&) {
  ui.title("PROPULSION");
  const bool powered = state.ship.power.engines;
  ui.text({.10f, .27f, .80f, .14f}, powered ? "ENGINES ONLINE" : "ENGINES OFFLINE", 33, powered ? mint : amber);
  ui.button(layout::engine_switch, powered ? "CUT POWER" : "RESTORE POWER", powered ? 0x713d2b : selected, 35);
}

void draw_helm_plate(const canvas& ui, const cabin_state& state, const operator_state&) {
  ui.text({.07f, .18f, .86f, .37f}, "CAPTAIN", 48, phosphor);
  if (state.crew.aimed_at == station_id::captain)
    ui.text({.07f, .61f, .86f, .18f}, "E  OPEN CONSOLE", 26, phosphor_dim);
}

void draw_console_backdrop(const canvas& ui, const cabin_state&, const operator_state&) {
  ui.fill({0, 0, 1, 1}, console_black);
}

void draw_status(const canvas& ui, const cabin_state& state, const operator_state&) {
  ui.text({.065f, .038f, .36f, .18f}, "STATUS", 47);
  ui.button({.50f, .055f, .43f, .14f}, state.ship.status.faults_only ? "FAULTS ONLY" : "ALL SYSTEMS", tile, 27);
  ui.fill({.075f, .22f, .85f, .006f}, selected);
  ui.fill({.12f, .275f, .105f, .56f}, tile, 11);
  for (size_t i = 0; i < modules.size(); ++i) {
    const auto condition = state.ship.breaker.condition[i];
    if (state.ship.status.faults_only && condition == fault::fixed) continue;
    const auto row = layout::status_rows[i];
    const auto tint = fault_colours[size_t(condition)];
    ui.fill({.155f, row.centre().y - .021f, .035f, .042f}, condition == fault::fixed ? mint : 0xff9473, 5);
    ui.fill({.27f, row.y, .66f, row.h}, state.ship.status.module == int(i) ? selected : tile, 4);
    ui.text({.299f, row.y, .39f, row.h}, modules[i], 30);
    ui.text({.695f, row.y, .21f, row.h}, faults[size_t(condition)], 29, tint, align::right);
  }
  if (state.ship.status.faults_only && std::ranges::all_of(state.ship.breaker.condition, [](const fault f) { return f == fault::fixed; }))
    ui.text({.30f, .32f, .61f, .18f}, "NO FAULTS", 41, mint);
}

void draw_radio(const canvas& ui, const cabin_state& state, const operator_state&) {
  ui.title("RADIO");
  if (!state.motion.preview_contacts) {
    ui.text({.075f, .35f, .85f, .18f}, "NO SIGNAL", 34, dim);
    return;
  }
  const auto contacts = preview_contacts();
  for (size_t i = 0; i < contacts.size(); ++i) {
    const auto row = layout::status_rows[i];
    const auto& contact = contacts[i];
    const float range = glm::distance(contact.position, state.motion.position);
    ui.fill(row, state.ship.radio.selected == i ? selected : tile, 4);
    ui.text({.104f, row.y, .46f, row.h}, contact.name, 30);
    ui.text({.61f, row.y, .275f, row.h}, std::format("{:.0f} m", range), 29, dim, align::right);
  }
  const auto& radio = state.ship.radio;
  ui.button({.07f, .86f, .86f, .109f},
            radio.mark && radio.mark->position == contacts[radio.selected].position ? "MARK SENT" : "MARK SIGNAL");
}

void draw_locker(const canvas& ui, const cabin_state& state, const operator_state&) {
  ui.title("LOCKER");
  ui.text({.51f, .098f, .416f, .108f}, "STORE / POCKET", 20, dim, align::right);
  constexpr std::array<std::string_view, 2> names{"TOOLS", "PARTS"};
  for (size_t i = 0; i < names.size(); ++i) {
    const auto row = layout::status_rows[i];
    ui.fill(row, state.ship.locker.slot == i ? selected : tile, 4);
    ui.text({.105f, row.y, .40f, row.h}, names[i], 33);
    ui.text({.53f, row.y, .35f, row.h}, std::format("{} / {}", state.ship.locker.stock[i], state.crew.pockets[i]),
            32, mint, align::right);
  }
  ui.button(layout::return_item, "PUT");
  ui.button(layout::take, "TAKE");
}

void draw_optic(const canvas& ui, const cabin_state& state, const operator_state& hands) {
  const auto& optics = state.ship.optics;
  ui.fill({.04f, .05f, .42f, .135f}, panel, 4);
  ui.text({.06f, .05f, .38f, .135f}, optics.periscope ? "PERISCOPE" : "TURRET / 6 READY", 34);
  ui.line({.480f, .50f}, {.520f, .50f}, ink);
  ui.line({.50f, .468f}, {.50f, .532f}, ink);
  ui.button(layout::optic_light, optics.light[optics.device()] ? "LIGHT ON" : "LIGHT OFF");
  ui.button(layout::optic_back, "BACK");
  ui.cursor(hands.cursor);
}

struct screen_transform {
  glm::vec4 origin;
  glm::vec4 across;
  glm::vec4 down;
};
struct screen_vertex {
  visage::gui_vertex_t ui;
  uint32_t panel;
};
static_assert(sizeof(screen_transform) == 48 && sizeof(screen_vertex) == 24);

std::span<std::byte> buffer(painter::graphics_base& graphics, const std::string_view name, const size_t size) {
  const auto slot = graphics.find_resource(name);
  if (slot == painter::invalid_resource_slot) error{}("Interior screen buffer '{}' is missing", name);
  const auto frame = graphics.get_current_buffer_resource_frame(slot);
  if (!frame.mapped || size > frame.sub.size)
    error{}("Interior screen buffer '{}': {} bytes requested, capacity {}, mapped {}", name, size, frame.sub.size, frame.mapped != nullptr);
  return {static_cast<std::byte*>(frame.mapped) + frame.sub.offset, size};
}

void upload_bytes(painter::graphics_base& graphics, const std::string_view name, const std::span<const std::byte> packet) {
  if (!packet.empty()) std::ranges::copy(packet, buffer(graphics, name, packet.size()).begin());
}

struct sonar_plot_packet {
  glm::vec4 points;
  glm::vec4 navigation;
  glm::vec4 indicators;
  glm::vec4 autopilot;
};

constexpr int sonar_cells = 128;
struct sonar_packet {
  glm::vec4 display;
  std::array<sonar_plot_packet, 2> plots;
  std::array<std::array<uint32_t, sonar_cells * sonar_cells>, 2> echoes;
};
static_assert(sizeof(sonar_packet) == 131216);

void hide_sonars(painter::graphics_base& graphics) {
  const glm::vec4 display(0);
  upload_bytes(graphics, "deck_sonar_data", std::as_bytes(std::span(&display, 1)));
}

void prepare_sonars(sonar_packet& packet, std::vector<sonar_return>& returns,
                   const cabin_state& state, const operator_state& hands, const sonar_history& history) {
  const auto& nav = state.ship.sonar;
  const auto& motion = state.motion;
  const auto& helm = state.ship.helm;
  const bool powered = state.ship.power.engines;
  const float range = nav.range();
  packet.display = glm::vec4(1, 0, 0, 0);
  for (const auto view : sonar_views) {
    const auto area = sonar_area(view);
    const auto point = [&](const glm::dvec3 position) { return area.local(sonar_point(view, position, motion, range)); };
    const auto own = point(motion.position);
    const auto mark = nav.mark ? point(nav.destination().value_or(nav.mark->position)) : glm::vec2(-2);
    const auto ordered = std::remainder(ordered_course(helm, motion) - motion.heading, turn);
    float preview = 9.0f;
    if (view == sonar_view::plan && sonar_opening(view).contains(hands.cursor)) {
      const auto course = hands.plan_press ? hands.plan_press->course : sonar_course(hands.cursor, motion, range);
      preview = std::remainder(course - motion.heading, turn);
    }
    const float depth = nav.target_y ? point({motion.position.x, *nav.target_y, motion.position.z}).y : -1.0f;
    const bool ready = hands.plan_press && hands.plan_press->ticks >= layout::course_hold_ticks;
    glm::vec4 autopilot(0);
    if (helm.automatic()) {
      const auto target = point(helm.target_position);
      const auto delta = target - own;
      const auto edge = glm::max(delta / (glm::vec2(.967f) - own), -delta / (own - glm::vec2(.033f)));
      const float factor = std::max(edge.x, edge.y);
      // Intersect the direction from the hull with the inset viewport for distant targets.
      const auto glyph = factor > 1 ? own + delta / factor : target;
      autopilot = {target, glyph.x, glyph.y};
    }
    packet.plots[size_t(view)] = {{own, mark.x, mark.y}, {ordered, preview, depth, history.wave_radius(state)},
                                 {float(ready), float(powered), float(nav.target_y.has_value()), float(helm.automatic())},
                                 autopilot};

    history.visible(state, view, returns);
    auto& cells = packet.echoes[size_t(view)];
    cells.fill(0);
    for (const auto& echo : returns) {
      const auto p = echo.uv * float(sonar_cells);
      if (p.x < 0 || p.x >= sonar_cells || p.y < 0 || p.y >= sonar_cells) continue;
      const auto cell = glm::ivec2(p);
      const auto fraction = glm::uvec2((p - glm::vec2(cell)) * 256.0f);
      const auto level = uint32_t(std::clamp(echo.strength, 0.0f, 1.0f) * 255.0f);
      if (level == 0) continue;
      auto& slot = cells[size_t(cell.y * sonar_cells + cell.x)];
      slot = std::max(slot, level << 24 | uint32_t(echo.passive) << 16 | fraction.y << 8 | fraction.x);
    }
  }
}

void bind_font_atlas(painter::graphics_base& graphics, const painter::assets_base& assets, const uint32_t font_index) {
  const auto slot = graphics.find_descriptor("deck_ui_textures");
  if (slot == painter::invalid_resource_slot) error{}("Interior screen texture descriptor is missing");
  const auto& descriptor = graphics.descriptors[slot];
  if (font_index >= descriptor.texture_count || font_index >= assets.texture_slots.size() ||
      assets.texture_slots[font_index].view == VK_NULL_HANDLE)
    error{}("Interior screen font slot {} is invalid for {} textures", font_index, descriptor.texture_count);

  std::vector<vk::DescriptorImageInfo> images(descriptor.texture_count,
    {vk::Sampler{}, vk::ImageView(assets.default_texture_view()), vk::ImageLayout::eShaderReadOnlyOptimal});
  images[font_index].imageView = assets.texture_slots[font_index].view;
  for (const auto set : descriptor.sets) {
    if (set == VK_NULL_HANDLE) continue;
    const vk::WriteDescriptorSet write(set, uint32_t(descriptor.layout.size()), 0, descriptor.texture_count,
                                      vk::DescriptorType::eSampledImage, images.data());
    vk::Device(graphics.device).updateDescriptorSets(write, nullptr);
  }
}

} // namespace

struct cabin_screens::data {
  struct window_coordinates {
    float x;
    float width;
  };

  font_sizes fonts{};
  nk_allocator allocator{};
  nk_context context{};
  nk_buffer draw_commands{}, vertex_data{}, index_data{};
  std::vector<screen_transform> transforms;
  std::vector<window_coordinates> windows;
  std::vector<screen_vertex> vertices;
  std::vector<visage::gui_draw_command_t> commands;
  std::vector<sonar_return> returns;
  sonar_packet sonar_pixels;
  const uint32_t sonar_hz;
  const uint32_t sonar_pass;
  const uint32_t sonar_counter;
  std::optional<uint64_t> sonar_sample;
  float next_x = 0;

  data(const visage::font_t& source, const painter::graphics_base& graphics, const uint32_t hz)
    : sonar_hz(hz), sonar_pass(graphics.find_execution_pass("deck_sonar_textures")),
      sonar_counter(graphics.find_counter("sonar_refresh")) {
    if (sonar_pass == painter::invalid_resource_slot || sonar_counter == painter::invalid_resource_slot)
      error{}("Interior screens: sonar refresh pass or counter is missing");
    for (size_t i = 1; i < fonts.size(); ++i) {
      fonts[i] = *source.nkfont;
      fonts[i].height = float(i);
    }
    allocator.alloc = [](nk_handle, void*, const size_t size) { return std::malloc(size); };
    allocator.free = [](nk_handle, void* memory) { std::free(memory); };
    if (!nk_init(&context, &allocator, &fonts[24])) error{}("Interior screen Nuklear initialization failed");
    context.style.window.fixed_background = nk_style_item_color(nk_rgba(0, 0, 0, 0));
    context.style.window.padding = nk_vec2(0, 0);
    context.style.window.border = 0;
    nk_buffer_init(&draw_commands, &allocator, 4096);
    nk_buffer_init(&vertex_data, &allocator, 16384);
    nk_buffer_init(&index_data, &allocator, 8192);
  }

  ~data() {
    nk_buffer_free(&index_data);
    nk_buffer_free(&vertex_data);
    nk_buffer_free(&draw_commands);
    nk_free(&context);
  }

  using display_contents = void (*)(const canvas&, const cabin_state&, const operator_state&);

  void refresh_sonars(painter::graphics_base& graphics, const cabin_state& state, const operator_state& hands,
                      const sonar_history& sonar) {
    const uint64_t sample = state.tick * sonar_hz / tick_hz;
    if (graphics.pass_executes_this_frame(sonar_pass)) {
      prepare_sonars(sonar_pixels, returns, state, hands, sonar);
      upload_bytes(graphics, "deck_sonar_data", std::as_bytes(std::span(&sonar_pixels, 1)));
      sonar_sample = sample;
    } else if (sonar_sample != sample) {
      const auto previous = graphics.counter_last_advance[sonar_counter];
      const auto gap = graphics.counter_min_advance_gap[sonar_counter];
      if (previous == UINT32_MAX || graphics.current_frame_index() - previous >= gap)
        graphics.inc_counter(sonar_counter); // The next prepare_frame() rotates the cached textures.
    }
  }

  void hide(painter::graphics_base& graphics) {
    if (!graphics.pass_executes_this_frame(sonar_pass)) return;
    hide_sonars(graphics);
    sonar_sample.reset();
  }

  void add(const surface& face, const cabin_state& state, const operator_state& hands, const char* title, const display_contents draw,
           const bool focused, const bool glass = false, const glm::vec2 clip_scale = glm::vec2(0)) {
    const float width = std::round(canvas_height * glm::length(face.across) / glm::length(face.down));
    nk_handle owner{};
    owner.id = int(windows.size());
    windows.push_back({next_x, width});
    const bool viewport = clip_scale.x > 0.0f;
    transforms.push_back({glm::vec4(face.top_left, viewport ? 1.0f : 0.0f),
                          glm::vec4(face.across, clip_scale.x), glm::vec4(face.down, clip_scale.y)});

    // Set the owner before nk_begin emits commands, as in the PF05 world windows.
    context.userdata = owner;
    if (nk_begin(&context, title, nk_rect(next_x, 0, width, canvas_height), NK_WINDOW_NO_INPUT | NK_WINDOW_NO_SCROLLBAR)) {
      nk_set_user_data(&context, owner);
      const canvas ui{nk_window_get_canvas(&context), fonts, next_x, width, sonar_sample.has_value()};
      if (!glass && !viewport) {
        ui.fill({0, 0, 1, 1}, focused ? 0x558982 : selected);
        ui.fill({.009f, .012f, .982f, .976f}, panel);
      }
      draw(ui, state, hands);
      if (focused) ui.cursor(hands.cursor);
    }
    nk_end(&context);
    next_x += width + 16;
  }

  void convert(const uint32_t width, const uint32_t height) {
    static const nk_draw_vertex_layout_element layout[] = {
      {NK_VERTEX_POSITION, NK_FORMAT_FLOAT, offsetof(visage::gui_vertex_t, pos)},
      {NK_VERTEX_TEXCOORD, NK_FORMAT_FLOAT, offsetof(visage::gui_vertex_t, uv)},
      {NK_VERTEX_COLOR, NK_FORMAT_R8G8B8A8, offsetof(visage::gui_vertex_t, color)},
      {NK_VERTEX_LAYOUT_END}};
    nk_convert_config config{};
    config.vertex_layout = layout;
    config.vertex_size = sizeof(visage::gui_vertex_t);
    config.vertex_alignment = alignof(visage::gui_vertex_t);
    config.tex_null = nk_draw_null_texture{nk_handle{}, nk_vec2(0, 0)};
    config.circle_segment_count = config.curve_segment_count = config.arc_segment_count = 16;
    config.global_alpha = 1;
    config.shape_AA = config.line_AA = NK_ANTI_ALIASING_ON;
    nk_buffer_clear(&draw_commands);
    nk_buffer_clear(&vertex_data);
    nk_buffer_clear(&index_data);
    const auto result = nk_convert(&context, &draw_commands, &vertex_data, &index_data, &config);
    if (result != NK_CONVERT_SUCCESS) error{}("Interior screen Nuklear conversion failed with flags {}", result);

    constexpr uint32_t unassigned = UINT32_MAX;
    const auto* source = static_cast<const visage::gui_vertex_t*>(vertex_data.memory.ptr);
    const auto* indices = static_cast<const visage::gui_index_t*>(index_data.memory.ptr);
    const size_t vertex_count = vertex_data.allocated / sizeof(visage::gui_vertex_t);
    const size_t index_count = index_data.allocated / sizeof(visage::gui_index_t);
    commands.clear();
    vertices.clear();
    vertices.resize(vertex_count, screen_vertex{{}, unassigned});
    size_t first = 0;
    const nk_draw_command* command = nullptr;
    nk_draw_foreach(command, &context, &draw_commands) {
      if (!command->elem_count) continue;
      const auto owner = uint32_t(command->userdata.id);
      const auto end = first + command->elem_count;
      if (owner >= windows.size() || end > index_count)
        error{}("Interior screen draw: panel {} of {}, index end {} of {}", owner, windows.size(), end, index_count);
      const auto coords = windows[owner];
      for (; first < end; ++first) {
        const auto index = indices[first];
        if (index >= vertex_count) error{}("Interior screen index {} exceeds {} vertices", index, vertex_count);
        auto& vertex = vertices[index];
        if (vertex.panel == owner) continue;
        if (vertex.panel != unassigned) error{}("Interior screen vertex {} belongs to two windows", index);
        vertex = {source[index], owner};
        vertex.ui.pos[0] = (vertex.ui.pos[0] - coords.x) / coords.width;
        vertex.ui.pos[1] /= canvas_height;
      }
      // Painter scissors in viewport pixels. The canvas fits labels to their own pane cells.
      visage::gui_draw_command_t draw{};
      draw.elem_count = command->elem_count;
      draw.clip_w = float(width);
      draw.clip_h = float(height);
      draw.texture_id = uint32_t(command->texture.id);
      commands.push_back(draw);
    }
    nk_clear(&context);
  }
};

cabin_screens::cabin_screens(pg::render_resources& resources, painter::graphics_base& graphics, painter::assets_base& assets,
                             const uint32_t sonar_hz) {
  const auto handle = resources.load_overlay_font(assets);
  auto* resource = handle.get<visage::font_resource>();
  auto* font = resource->font();
  font->set_texture_id(resource->gpu_index);
  bind_font_atlas(graphics, assets, resource->gpu_index);
  impl_ = std::make_unique<data>(*font, graphics, sonar_hz);
}

cabin_screens::~cabin_screens() = default;

void cabin_screens::upload(painter::graphics_base& graphics, const cabin_state& state, const operator_state& hands,
                           const glm::vec3 eye,
                           const bool overview, const surface& optic_glass, const uint32_t width, const uint32_t height,
                           const sonar_history& sonar, const glm::mat4& cabin_to_view_frame, const bool include_cabin) {
  auto& batch = *impl_;
  batch.transforms.clear();
  batch.windows.clear();
  batch.next_x = 0;
  nk_input_begin(&batch.context);
  nk_input_end(&batch.context);
  const auto placed = [&](const surface& face) {
    return surface{face.id, glm::vec3(cabin_to_view_frame * glm::vec4(face.top_left, 1)),
      glm::vec3(cabin_to_view_frame * glm::vec4(face.across, 0)), glm::vec3(cabin_to_view_frame * glm::vec4(face.down, 0))};
  };
  const bool fullscreen = include_cabin && !overview && !state.crew.remote && state.crew.focused == station_id::captain;
  if (fullscreen) {
    batch.refresh_sonars(graphics, state, hands, sonar);
    const float aspect = float(std::max(width, 1u)) / float(std::max(height, 1u));
    const surface viewport{station_id::captain, {}, {aspect, 0, 0}, {0, 1, 0}};
    const surface console{station_id::captain, {}, {layout::captain_aspect, 0, 0}, {0, 1, 0}};
    batch.add(viewport, state, hands, "console_background", draw_console_backdrop, false, false, glm::vec2(1));
    batch.add(console, state, hands, "captain_console", draw_helm, true, false, layout::captain_view_scale(aspect));
  } else {
    batch.hide(graphics);
    for (const auto& face : stations()) {
      if (!include_cabin || glm::dot(eye - face.top_left, face.normal()) <= 0) continue;
      const bool focused = !overview && !state.crew.remote && state.crew.focused == face.id;
      switch (face.id) {
        case station_id::captain: batch.add(placed(face), state, hands, "helm_plate", draw_helm_plate, false); break;
        case station_id::status: batch.add(placed(face), state, hands, "status", draw_status, focused); break;
        case station_id::radio: batch.add(placed(face), state, hands, "radio", draw_radio, focused); break;
        case station_id::engineering: batch.add(placed(face), state, hands, "engineering", draw_engineering, focused); break;
        case station_id::airlock: batch.add(placed(face), state, hands, "airlock", draw_airlock, false, true); break;
        case station_id::locker: batch.add(placed(face), state, hands, "locker", draw_locker, focused); break;
        default: break;
      }
    }
    if (!overview && state.crew.remote)
      batch.add(placed(optic_glass), state, hands, "optic_glass", draw_optic, true, true);
  }
  batch.convert(width, height);
  upload_bytes(graphics, "deck_ui_vertices", std::as_bytes(std::span(batch.vertices)));
  upload_bytes(graphics, "deck_ui_indices",
    {static_cast<const std::byte*>(batch.index_data.memory.ptr), batch.index_data.allocated});
  upload_bytes(graphics, "deck_ui_transforms", std::as_bytes(std::span(batch.transforms)));
  const auto command_bytes = std::as_bytes(std::span(batch.commands));
  const uint32_t count = uint32_t(batch.commands.size());
  auto output = buffer(graphics, "deck_ui_commands", sizeof(count) + command_bytes.size());
  std::memcpy(output.data(), &count, sizeof(count));
  std::ranges::copy(command_bytes, output.begin() + sizeof(count));
}

void cabin_screens::clear(painter::graphics_base& graphics) {
  impl_->hide(graphics);
  const uint32_t count = 0;
  std::memcpy(buffer(graphics, "deck_ui_commands", sizeof(count)).data(), &count, sizeof(count));
}

}
