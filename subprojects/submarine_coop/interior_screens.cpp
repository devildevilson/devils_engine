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
#include <string>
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
#include "devils_engine/visage/world_ui.h"

#include "console.h"
#include "screen_scripts.h"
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
// The captain's console on its post draws at three times the reference pixels, close to the full-screen console in
// the 1200x740 window: font sizes round to whole pixels, and at 240 px the small labels would round coarsely.
constexpr float captain_post_height = 3 * canvas_height;

nk_color colour(const uint32_t rgb) { return nk_rgb((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255); }
// Compass 000 is world +X and 090 is world +Z, as in frame.h.
int heading_degrees(const float radians) { return (int(std::lround(radians * 360 / turn)) % 360 + 360) % 360; }

enum class align { left, centre, right };

// The fonts of the screens by their place in the batch. Crimson stays on the post screens; the captain's console
// engraves its labels in B612, shows numbers on 14-segment LCDs and prints sonar readouts in Share Tech Mono.
enum class typeface : uint32_t { serif, engraved, segments, readout };
constexpr std::array<std::string_view, 4> typeface_ids{
  "fonts/crimson.roman", "fonts/B612/B612-Regular", "fonts/dseg14-classic/dseg14-classic-latin-400-normal",
  "fonts/Share_Tech_Mono/ShareTechMono-Regular"};
// Tuned for the Crimson atlas before the other fonts came; the others are measured by their capital H.
constexpr float serif_cap_centre = .69f;

// The screens draw in fractions of the window through the engine canvas. The adapter keeps the cabin's rect type
// and 0xRRGGBB colours. Sizes in pixels — radii, weights, fonts, paddings — are given for a window 240 px high
// (canvas_height); scale turns them into pixels of the actual window, so a full-screen console draws at the
// resolution of the viewport.
struct canvas {
  visage::world_ui_canvas surface;
  nk_command_buffer* commands;
  bool sonar_ready;
  float scale;

  canvas(const visage::world_ui_canvas& target, const bool sonar)
    : surface(target), commands(target.commands()), sonar_ready(sonar), scale(target.size().y / canvas_height) {}

  static visage::ui_rect area(const rect value) { return {value.x, value.y, value.w, value.h}; }
  struct nk_rect pixels(const rect value) const { return surface.pixels(area(value)); }
  float px(const float reference) const { return reference * scale; }
  void fill(const rect value, const uint32_t paint, const float radius = 0) const {
    surface.fill(area(value), colour(paint), px(radius));
  }
  void line(const glm::vec2 a, const glm::vec2 b, const uint32_t paint, const float weight = 2) const {
    surface.line(a, b, colour(paint), px(weight));
  }
  void disc(const glm::vec2 centre, const float radius, const uint32_t paint) const {
    surface.disc(centre, px(radius), colour(paint));
  }

  void text(const rect value, const std::string_view label, const float preferred, const uint32_t paint = ink,
            const align where = align::left, const float padding = 4, const typeface font = typeface::serif) const {
    const auto placement = where == align::centre ? visage::text_align::centre
                         : where == align::right ? visage::text_align::right : visage::text_align::left;
    surface.text(area(value), label, int(std::lround(px(preferred))), colour(paint), placement, px(padding),
                 uint32_t(font));
  }
  // Width in reference pixels of a line at the preferred size, before fitting.
  float text_width(const std::string_view label, const float preferred, const typeface font) const {
    return surface.text_width(label, int(std::lround(px(preferred))), uint32_t(font)) / scale;
  }

  void button(const rect value, const std::string_view label, const uint32_t paint = selected, const int size = 27) const {
    fill(value, paint, 4);
    text(value, label, size, ink, align::centre);
  }

  void title(const std::string_view name) const {
    text({.065f, .038f, .87f, .18f}, name, 48);
    fill({.075f, .222f, .85f, .006f}, selected);
  }

  void cursor(const glm::vec2 p) const {
    const auto size = surface.size();
    const float x = px(9) / size.x;
    const float y = px(9) / size.y;
    fill({p.x - x, p.y - .005f, x * 2, .010f}, amber);
    fill({p.x - px(1.2f) / size.x, p.y - y, px(2.4f) / size.x, y * 2}, amber);
  }
};

using display = void (*)(const canvas&, const cabin_state&, const operator_state&);

// The screen scripts draw through the same canvas as the C++ screens.
class canvas_painter final : public screen_painter {
public:
  explicit canvas_painter(const canvas& target) : ui_(target) {}
  glm::vec2 size() const override { return ui_.surface.size(); }
  void fill(const float x, const float y, const float w, const float h, const uint32_t rgb, const float radius) override {
    ui_.fill({x, y, w, h}, rgb, radius);
  }
  void line(const float x1, const float y1, const float x2, const float y2, const uint32_t rgb, const float weight) override {
    ui_.line({x1, y1}, {x2, y2}, rgb, weight);
  }
  void disc(const float x, const float y, const float radius_px, const uint32_t rgb) override { ui_.disc({x, y}, radius_px, rgb); }
  void text(const float x, const float y, const float w, const float h, const std::string_view value, const int size_px,
            const uint32_t rgb, const align where, const float padding_px) override {
    const auto placement = where == align::centre ? interior::align::centre
                         : where == align::right ? interior::align::right : interior::align::left;
    ui_.text({x, y, w, h}, value, size_px, rgb, placement, padding_px);
  }

private:
  const canvas& ui_;
};

constexpr uint32_t console_black = 0x020805;
constexpr uint32_t phosphor = 0x9cd4a6;
constexpr uint32_t autopilot_ink = 0x8ed9ff;
constexpr uint32_t engraved_ink = 0xe2d9b8;
constexpr int key_font_size = 6;

void captain_key(const canvas& ui, const rect key, const std::string_view label, const bool selected = false) {
  ui.fill({key.x, key.y + .003f, key.w, key.h + .005f}, 0x050706, 3);
  ui.fill(key, selected ? 0x56665a : 0x41443a, 3);
  ui.fill({key.x + .002f, key.y + .004f, key.w - .004f, key.h - .009f},
          selected ? 0x303e32 : 0x242821, 2);
  ui.line({key.x + .004f, key.y + .004f}, {key.x + key.w - .004f, key.y + .004f}, 0x686a57, 1);
  ui.text({key.x, key.y + .004f, key.w, key.h}, label, key_font_size, 0x0d100a, align::centre, 2, typeface::engraved);
  ui.text(key, label, key_font_size, engraved_ink, align::centre, 2, typeface::engraved);
}

void captain_switch(const canvas& ui, const rect sw, const std::string_view left_label, const std::string_view right_label,
                    const bool right) {
  const auto axis = sw.centre();
  const glm::vec2 left_lamp{sw.x + .017f, sw.y + .047f};
  const glm::vec2 right_lamp{sw.x + sw.w - .017f, left_lamp.y};
  ui.fill({sw.x, sw.y + .025f, sw.w, sw.h - .015f}, 0x070a08, 4);
  ui.text({sw.x - .004f, sw.y, .047f, .036f}, left_label, 5, engraved_ink, align::centre, 1, typeface::engraved);
  ui.text({sw.x + sw.w - .043f, sw.y, .047f, .036f}, right_label, 5, engraved_ink, align::centre, 1, typeface::engraved);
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

// A 14-segment LCD: every position shows its unlit segments, as on a real display. In DSEG14 '~' lights all
// fourteen segments and '!' is a blank as wide as a digit (the space is narrower); the narrow '.' and ':' keep
// their own width, so the ghost lies exactly under the value.
void lcd_value(const canvas& ui, const rect screen, const std::string_view value) {
  constexpr uint32_t lcd_ink = 0x020602;
  constexpr uint32_t lcd_ghost = 0x3d5035;
  constexpr float lcd_font_size = 6.5f;
  ui.fill(screen, 0x090c07, 2);
  ui.fill({screen.x + .003f, screen.y + .005f, screen.w - .006f, screen.h - .010f}, 0x4a6140, 1);
  ui.line({screen.x + .006f, screen.y + .010f}, {screen.x + screen.w - .006f, screen.y + .010f}, 0x637452, 1);
  std::string lit(value);
  std::string ghost(value);
  for (size_t i = 0; i < lit.size(); ++i) {
    if (lit[i] == ' ') lit[i] = '!';
    if (ghost[i] != '.' && ghost[i] != ':') ghost[i] = '~';
  }
  ui.text(screen, ghost, lcd_font_size, lcd_ghost, align::centre, 2, typeface::segments);
  ui.text(screen, lit, lcd_font_size, lcd_ink, align::centre, 2, typeface::segments);
}

// A readout on the sonar glass: a dark plate as wide as the line, so the plot stays visible around it.
void sonar_readout(const canvas& ui, const rect area, const std::string_view value, const uint32_t paint,
                   const align where) {
  constexpr float readout_font_size = 7;
  constexpr float padding = 3;
  const float width = ui.px(ui.text_width(value, readout_font_size, typeface::readout) + 2 * padding) / ui.surface.size().x;
  rect plate = area;
  plate.w = std::min(area.w, width);
  if (where == align::right) plate.x = area.x + area.w - plate.w;
  nk_fill_rect(ui.commands, ui.pixels(plate), ui.px(1), nk_rgba(0x06, 0x18, 0x12, 224));
  ui.text(plate, value, readout_font_size, paint, align::centre, padding, typeface::readout);
}

void draw_thrust_lever(const canvas& ui, const float value, const bool engaged) {
  const auto track = layout::console().thrust;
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
  const auto track = layout::console().depth_track;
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

  ui.fill(layout::console().depth_control, 0x2a2e24, 3);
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

// The colours of the sonar shader, in the same space as the screen's vertex colours.
constexpr uint32_t sonar_phosphor = 0x6ee687;
constexpr uint32_t sonar_amber = 0xf0852e;

// The course preview follows the operator's cursor every frame in front of the sonar picture, which refreshes at
// sonar_hz: a dashed bearing from the hull and a dashed arc from the bow to it, amber once release sets the course.
// Lengths are in fractions of the plan and the stroke matches the 512 texel sonar picture.
void draw_course_preview(const canvas& ui, const cabin_state& state, const operator_state& hands, const rect area) {
  const auto course = captain_preview(hands.cursor, state, hands.captain);
  if (!course) return;
  const auto& motion = state.motion;
  const float angle = std::remainder(*course - motion.heading, turn);
  const auto origin = area.local(sonar_point(sonar_view::plan, motion.position, motion, state.ship.sonar.range()));
  const auto at = [&](const float bearing, const float distance) {
    return area.point(origin + distance * glm::vec2(std::sin(bearing), -std::cos(bearing)));
  };
  const uint32_t paint = captain_course_ready(hands.captain) ? sonar_amber : sonar_phosphor;
  const float weight = 2.1f * ui.pixels(area).h / 512 / ui.scale;
  constexpr float bearing_length = .23f;
  constexpr float bearing_dash = .034f;
  for (float start = 0; start < bearing_length; start += bearing_dash) {
    ui.line(at(angle, start), at(angle, std::min(start + .57f * bearing_dash, bearing_length)), paint, weight);
  }
  constexpr float arc_radius = .145f;
  constexpr float arc_dash = .21f;
  constexpr float arc_step = .035f;
  const float span = std::abs(angle);
  const float side = angle < 0 ? -1.0f : 1.0f;
  for (float start = 0; start < span; start += arc_dash) {
    const float end = std::min(start + .60f * arc_dash, span);
    const int pieces = std::max(1, int(std::ceil((end - start) / arc_step)));
    for (int i = 0; i < pieces; ++i) {
      const float a = std::lerp(start, end, float(i) / pieces);
      const float b = std::lerp(start, end, float(i + 1) / pieces);
      ui.line(at(side * a, arc_radius), at(side * b, arc_radius), paint, weight);
    }
  }
}

// hands == nullptr draws the console for a passer-by: no course preview, which belongs to the operator's gesture.
void draw_sonar_plot(const canvas& ui, const cabin_state& state, const operator_state* hands, const sonar_view view) {
  const auto area = sonar_area(view);
  const auto opening = sonar_opening(view);
  const auto& nav = state.ship.sonar;
  const auto& motion = state.motion;
  const auto& helm = state.ship.helm;
  const bool plan = view == sonar_view::plan;
  const float frame = layout::console().sonar_frame_overhang;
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
  if (plan && hands) draw_course_preview(ui, state, *hands, area);
  // The inner frame lies in front of the image and cuts into the outermost texels.
  const float lip = layout::console().sonar_rim;
  const float face = lip * layout::console().aspect;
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
    if (const auto course = hands ? captain_preview(hands->cursor, state, hands->captain) : std::nullopt) {
      const bool ready = captain_course_ready(hands->captain);
      const auto message = ready ? "RELEASE TO SET" : hands->captain.plan_press ? "HOLD TO SET" : "PREVIEW";
      sonar_readout(ui, {left, top, right - left, row},
                    std::format("{}  {:03d}", message, heading_degrees(*course)), ready ? amber : phosphor, align::right);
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

// The same console for the operator and on the post's surface; hands == nullptr for passers-by.
void draw_helm(const canvas& ui, const cabin_state& state, const operator_state* hands) {
  const auto& helm = state.ship.helm;
  const bool powered = state.ship.power.engines;
  const auto& motion = state.motion;
  const auto& nav = state.ship.sonar;
  const auto command = state.command();
  ui.fill({0, 0, 1, 1}, 0x10110c);

  captain_switch(ui, layout::console().sonar_switch, "PASS", "ACT", nav.active);
  const rect course{.141f, .013f, .165f, .051f};
  lcd_value(ui, course, std::format("{:03d} / {:03d}", heading_degrees(motion.heading), heading_degrees(ordered_course(helm, motion))));
  ui.text({.142f, .065f, .067f, .036f}, "ACTUAL", 6, engraved_ink, align::centre, 1, typeface::engraved);
  ui.text({course.centre().x - .01f, .065f, .020f, .036f}, "/", 6, engraved_ink, align::centre, 1, typeface::engraved);
  ui.text({.238f, .065f, .067f, .036f}, "SET", 6, engraved_ink, align::centre, 1, typeface::engraved);
  const auto metric = [&](const float x, const float width, const char* label, const std::string& value) {
    lcd_value(ui, {x, .013f, width, .051f}, value);
    ui.text({x, .065f, width, .036f}, label, 6, engraved_ink, align::centre, 1, typeface::engraved);
  };
  metric(.317f, .079f, "FORWARD", std::format("{:+.1f}", motion.forward_speed));
  metric(.403f, .079f, "VERTICAL", std::format("{:+.1f}", motion.vertical_speed));
  metric(.489f, .056f, "X", std::format("{:.1f}", motion.position.x));
  metric(.552f, .056f, "Z", std::format("{:.1f}", motion.position.z));
  metric(.615f, .050f, "DEPTH", std::format("{:.1f}", -motion.position.y));
  ui.text({.670f, .009f, .309f, .031f}, "SONAR SCALE", 7, engraved_ink, align::centre, 4, typeface::engraved);
  for (size_t i = 0; i < sonar_ranges.size(); ++i) {
    captain_key(ui, layout::console().range_buttons[i], std::format("{:.0f} m", sonar_ranges[i]), nav.scale == i);
  }

  for (const auto view : sonar_views) draw_sonar_plot(ui, state, hands, view);
  const auto caption = [&](const rect face, const std::string_view label) {
    ui.text({face.x, .836f, face.w, .036f}, label, 6, engraved_ink, align::centre, 1, typeface::engraved);
  };
  caption(layout::console().sonar_plan, "PLAN VIEW");
  caption(layout::console().sonar_profile, "PROFILE VIEW");
  ui.text({.935f, .836f, .065f, .036f}, helm.automatic() ? "DEPTH" : "LIFT", 6, engraved_ink, align::centre, 1, typeface::engraved);

  captain_switch(ui, layout::console().auto_switch, "MAN", "AUTO", helm.automatic());
  captain_key(ui, layout::console().reset_thrust, "HEAVETO");
  const auto mode = !powered ? "ERROR" : helm.mode == helm_mode::holding ? "STILL"
                  : helm.mode == helm_mode::cruising ? "CRUISE" : command.coast ? "DRIFT" : "MANUAL";
  lcd_value(ui, {layout::console().cruise.x, .883f, layout::console().cruise.w, .036f}, mode);
  const bool ready = nav.destination().has_value() && helm.automatic() && powered;
  captain_key(ui, layout::console().cruise, "CRUISE", ready);
  constexpr rect hint{.358f, .889f, .097f, .040f};
  if (hands)
    ui.text(hint, "EXIT  ESC / S", key_font_size, engraved_ink, align::centre, 1, typeface::engraved);
  else if (state.crew.aimed_at == station_id::captain)
    ui.text(hint, "OPEN  E", key_font_size, phosphor, align::centre, 1, typeface::engraved);
  captain_key(ui, layout::console().forward_scope, "PERISCOPE");
  if (state.ship.radio.mark) captain_key(ui, layout::console().radio_target, "RADIO");

  if (state.ship.airlock.docking) {
    const auto dock = *state.ship.airlock.docking;
    const bool latched = dock.status == dock_status::berthed;
    const bool ready = dock.status == dock_status::ready;
    captain_key(ui, layout::console().port_mark, "PORT");
    captain_key(ui, layout::console().dock, latched ? "UNDOCK" : "DOCK", latched || ready);
    const auto label = latched ? "LATCHED" : ready ? "READY" : dock.status == dock_status::capturing ? "CAPTURE" :
                       dock.status == dock_status::align ? "ALIGN" : dock.status == dock_status::slow_down ? "SLOW" :
                       std::format("{:.1f} m", dock.distance);
    ui.text({layout::console().dock.x, .883f, layout::console().dock.w, .036f}, label, key_font_size, engraved_ink, align::centre, 1, typeface::engraved);
  }

  const bool manual_thrust = !helm.automatic() && powered;
  draw_thrust_lever(ui, command.thrust, manual_thrust);
  ui.text({.477f, .889f, .072f, .037f}, "ASTERN", 6, engraved_ink, align::left, 1, typeface::engraved);
  ui.text({layout::console().thrust.centre().x - .045f, .889f, .090f, .037f}, std::format("{:+.0f}%", command.thrust * 100),
          6, engraved_ink, align::centre, 1, typeface::engraved);
  ui.text({layout::console().thrust.x + layout::console().thrust.w - .072f, .889f, .072f, .037f}, "AHEAD", 6, engraved_ink, align::right, 1, typeface::engraved);
}

void draw_airlock(const canvas& ui, const cabin_state& state, const operator_state&) {
  const bool ready = state.ship.airlock.hatch_opening == 1;
  ui.text({.10f, .16f, .61f, .68f}, "AIRLOCK", 48, engraved_ink, align::centre);
  ui.disc({.85f, .5f}, 27, ready ? mint : amber);
}

void draw_captain_console(const canvas& ui, const cabin_state& state, const operator_state& hands) {
  draw_helm(ui, state, &hands);
}

void draw_captain_post(const canvas& ui, const cabin_state& state, const operator_state&) {
  draw_helm(ui, state, nullptr);
}

void draw_console_backdrop(const canvas& ui, const cabin_state&, const operator_state&) {
  ui.fill({0, 0, 1, 1}, console_black);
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

// Mirrors Plot of deck_sonar.comp.glsl.
struct sonar_plot_packet {
  glm::vec4 points; // Own position xy, selected mark zw.
  glm::vec4 navigation; // Ordered angle, selected depth, pulse radius, unused.
  glm::vec4 indicators; // Engines powered, depth confirmed, autopilot active, unused.
  glm::vec4 autopilot; // Actual goal xy, marker anchor zw.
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

// The sonar picture is the boat's: nothing of the operator's gesture goes into it.
void prepare_sonars(sonar_packet& packet, std::vector<sonar_return>& returns, const cabin_state& state,
                    const sonar_history& history) {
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
    const float depth = nav.target_y ? point({motion.position.x, *nav.target_y, motion.position.z}).y : -1.0f;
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
    packet.plots[size_t(view)] = {{own, mark.x, mark.y}, {ordered, depth, history.wave_radius(state), 0},
                                 {float(powered), float(nav.target_y.has_value()), float(helm.automatic()), 0},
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

void bind_font_atlases(painter::graphics_base& graphics, const painter::assets_base& assets,
                       const std::span<const uint32_t> font_indices) {
  const auto slot = graphics.find_descriptor("deck_ui_textures");
  if (slot == painter::invalid_resource_slot) error{}("Interior screen texture descriptor is missing");
  const auto& descriptor = graphics.descriptors[slot];
  std::vector<vk::DescriptorImageInfo> images(descriptor.texture_count,
    {vk::Sampler{}, vk::ImageView(assets.default_texture_view()), vk::ImageLayout::eShaderReadOnlyOptimal});
  for (const auto font_index : font_indices) {
    if (font_index >= descriptor.texture_count || font_index >= assets.texture_slots.size() ||
        assets.texture_slots[font_index].view == VK_NULL_HANDLE)
      error{}("Interior screen font slot {} is invalid for {} textures", font_index, descriptor.texture_count);
    images[font_index].imageView = assets.texture_slots[font_index].view;
  }
  for (const auto set : descriptor.sets) {
    if (set == VK_NULL_HANDLE) continue;
    const vk::WriteDescriptorSet write(set, uint32_t(descriptor.layout.size()), 0, descriptor.texture_count,
                                      vk::DescriptorType::eSampledImage, images.data());
    vk::Device(graphics.device).updateDescriptorSets(write, nullptr);
  }
}

} // namespace

struct cabin_screens::data {
  visage::world_ui_batch batch;
  std::vector<sonar_return> returns;
  sonar_packet sonar_pixels;
  const uint32_t sonar_hz;
  const uint32_t sonar_pass;
  const uint32_t sonar_counter;
  std::optional<uint64_t> sonar_sample;

  data(const std::span<const visage::world_ui_face> faces, const painter::graphics_base& graphics, const uint32_t hz)
    : batch(faces, {.max_font_px = 128, .default_font_px = 24}), sonar_hz(hz),
      sonar_pass(graphics.find_execution_pass("deck_sonar_textures")), sonar_counter(graphics.find_counter("sonar_refresh")) {
    if (sonar_pass == painter::invalid_resource_slot || sonar_counter == painter::invalid_resource_slot)
      error{}("Interior screens: sonar refresh pass or counter is missing");
    batch.context().style.window.padding = nk_vec2(0, 0);
  }


  void refresh_sonars(painter::graphics_base& graphics, const cabin_state& state, const sonar_history& sonar) {
    const uint64_t sample = state.tick * sonar_hz / tick_hz;
    if (graphics.pass_executes_this_frame(sonar_pass)) {
      prepare_sonars(sonar_pixels, returns, state, sonar);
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

  // Opaque panels draw their own frame; glass and full-screen windows only draw their contents.
  // draw(const canvas&) fills the window. Opaque panels draw their own frame; glass and full-screen windows only
  // draw their contents. The focused window shows the operator's cursor on top.
  template <class contents>
  void add(const std::string_view title, const glm::vec2 size, const visage::world_ui_transform& placement,
           const operator_state& hands, const contents& draw, const bool focused, const bool framed) {
    if (const auto target = batch.begin_window(title, size, placement)) {
      const canvas ui(*target, sonar_sample.has_value());
      if (framed) {
        ui.fill({0, 0, 1, 1}, focused ? 0x558982 : selected);
        ui.fill({.009f, .012f, .982f, .976f}, panel);
      }
      draw(ui);
      if (focused) ui.cursor(hands.cursor);
    }
    batch.end_window();
  }

  // height is the canvas height in pixels; above canvas_height the canvas scales its pixel sizes up.
  template <class contents>
  void add_surface(const surface& face, const std::string_view title, const operator_state& hands, const contents& draw,
                   const bool focused, const bool glass = false, const float height = canvas_height) {
    const glm::vec2 size{std::round(height * glm::length(face.across) / glm::length(face.down)), height};
    add(title, size, visage::place_on_surface(face, size), hands, draw, focused, !glass);
  }

  // A full-screen window has as many pixels as it covers in the viewport.
  template <class contents>
  void add_screen(const float aspect, const glm::vec2 clip_scale, const uint32_t viewport_height,
                  const std::string_view title, const operator_state& hands, const contents& draw, const bool focused) {
    const float height = std::max(1.0f, std::round(clip_scale.y * float(viewport_height)));
    const glm::vec2 size{std::round(height * aspect), height};
    add(title, size, visage::place_on_screen(clip_scale, size), hands, draw, focused, false);
  }
};

cabin_screens::cabin_screens(pg::render_resources& resources, painter::graphics_base& graphics, painter::assets_base& assets,
                             const uint32_t sonar_hz) {
  std::array<visage::world_ui_face, typeface_ids.size()> faces;
  std::array<uint32_t, typeface_ids.size()> slots;
  for (size_t i = 0; i < typeface_ids.size(); ++i) {
    const auto handle = resources.load_overlay_font(assets, typeface_ids[i]);
    auto* resource = handle.get<visage::font_resource>();
    auto* font = resource->font();
    font->set_texture_id(resource->gpu_index);
    slots[i] = resource->gpu_index;
    faces[i] = {font->nkfont.get(), i == size_t(typeface::serif) ? serif_cap_centre : visage::measure_cap_centre(*font->nkfont)};
  }
  bind_font_atlases(graphics, assets, slots);
  impl_ = std::make_unique<data>(faces, graphics, sonar_hz);
}

cabin_screens::~cabin_screens() = default;

void cabin_screens::upload(painter::graphics_base& graphics, screen_scripts& scripts, const cabin_state& state,
                           const operator_state& hands, const glm::vec3 eye,
                           const bool overview, const surface& optic_glass, const uint32_t width, const uint32_t height,
                           const sonar_history& sonar, const glm::mat4& cabin_to_view_frame, const bool include_cabin) {
  auto& screens = *impl_;
  auto& batch = screens.batch;
  batch.begin();
  const auto placed = [&](const surface& face) {
    surface result = face;
    result.top_left = glm::vec3(cabin_to_view_frame * glm::vec4(face.top_left, 1));
    result.across = glm::vec3(cabin_to_view_frame * glm::vec4(face.across, 0));
    result.down = glm::vec3(cabin_to_view_frame * glm::vec4(face.down, 0));
    return result;
  };
  const auto& crew = state.crew;
  const bool fullscreen = include_cabin && !overview && !crew.remote && crew.focused == station_id::captain;
  const auto native = [&](const display draw) {
    return [&state, &hands, draw](const canvas& ui) { draw(ui, state, hands); };
  };
  if (fullscreen) {
    screens.refresh_sonars(graphics, state, sonar);
    const float aspect = float(std::max(width, 1u)) / float(std::max(height, 1u));
    screens.add_screen(aspect, glm::vec2(1), height, "console_background", hands, native(draw_console_backdrop), false);
    screens.add_screen(layout::console().aspect, layout::captain_view_scale(aspect), height, "captain_console", hands,
                       native(draw_captain_console), true);
  } else {
    const auto facing = [&](const surface& face) {
      return include_cabin && glm::dot(eye - face.top_left, face.normal()) > 0;
    };
    // Passers-by see the captain's console on the post, with the same sonar pictures as the operator.
    if (facing(station_surface(station_id::captain))) screens.refresh_sonars(graphics, state, sonar);
    else screens.hide(graphics);
    for (const auto& face : stations()) {
      if (!facing(face)) continue;
      const bool focused = !overview && !crew.remote && crew.focused == face.id;
      if (scripts.has(face.id)) {
        const auto scripted = [&](const canvas& ui) {
          canvas_painter painter(ui);
          scripts.draw(face.id, painter, state);
        };
        screens.add_surface(placed(face), station_name(face.id), hands, scripted, focused);
        continue;
      }
      switch (face.id) {
        case station_id::captain:
          screens.add_surface(placed(face), "captain_post", hands, native(draw_captain_post), false, true, captain_post_height);
          break;
        case station_id::airlock: screens.add_surface(placed(face), "airlock", hands, native(draw_airlock), false, true); break;
        default: break;
      }
    }
    if (!overview && crew.remote)
      screens.add_surface(placed(optic_glass), "optic_glass", hands, native(draw_optic), true, true);
  }
  batch.convert(width, height);
  upload_bytes(graphics, "deck_ui_vertices", std::as_bytes(batch.vertices()));
  upload_bytes(graphics, "deck_ui_indices", std::as_bytes(batch.indices()));
  upload_bytes(graphics, "deck_ui_transforms", std::as_bytes(batch.transforms()));
  const auto command_bytes = std::as_bytes(batch.commands());
  const uint32_t count = uint32_t(batch.commands().size());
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
