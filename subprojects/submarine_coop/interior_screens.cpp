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
#include "cabin_panels.h"
#include "sonar.h"

namespace submarine_coop::interior {
namespace {

namespace painter = devils_engine::painter;
namespace visage = devils_engine::visage;
namespace pg = devils_engine::playground;
using devils_engine::utils::error;

constexpr uint32_t ink = 0xdceee6;
constexpr uint32_t dim = 0x93acae;
constexpr uint32_t amber = 0xf4c171;
constexpr uint32_t panel = 0x101d24;
constexpr uint32_t tile = 0x1f353e;
constexpr uint32_t selected = 0x355760;
constexpr float turn = 2 * std::numbers::pi_v<float>;
constexpr float canvas_height = 240;

nk_color colour(const uint32_t rgb) { return nk_rgb((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255); }
// Compass 000 is world +X and 090 is world +Z, as in frame.h.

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
  float scale;

  explicit canvas(const visage::world_ui_canvas& target)
    : surface(target), commands(target.commands()), scale(target.size().y / canvas_height) {}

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

constexpr uint32_t console_black = 0x020805;
constexpr uint32_t engraved_ink = 0xe2d9b8;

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
  cabin_panels panels;
  visage::world_ui_batch& batch;
  std::vector<sonar_return> returns;
  sonar_packet sonar_pixels;
  const uint32_t sonar_hz;
  const uint32_t sonar_pass;
  const uint32_t sonar_counter;
  std::optional<uint64_t> sonar_sample;

  data(const std::span<const visage::world_ui_face> faces, const cabin_sources& sources,
       const painter::graphics_base& graphics, const uint32_t hz)
    : panels(faces, {.max_font_px = 128, .default_font_px = 24}, sources), batch(panels.panels().batch()), sonar_hz(hz),
      sonar_pass(graphics.find_execution_pass("deck_sonar_textures")), sonar_counter(graphics.find_counter("sonar_refresh")) {
    if (sonar_pass == painter::invalid_resource_slot || sonar_counter == painter::invalid_resource_slot)
      error{}("Interior screens: sonar refresh pass or counter is missing");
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
      const canvas ui(*target);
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
    const auto size = panel_size(face, height);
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
                             const cabin_sources& sources, const uint32_t sonar_hz) {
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
  static_assert(typeface_ids.size() == cabin_face_count);
  impl_ = std::make_unique<data>(faces, sources, graphics, sonar_hz);
}

cabin_screens::~cabin_screens() = default;

void cabin_screens::upload(painter::graphics_base& graphics, const cabin_state& state, console& desk, const glm::vec3 eye,
                           const bool overview, const surface& optic_glass, const uint32_t width, const uint32_t height,
                           const sonar_history& sonar, const glm::mat4& cabin_to_view_frame, const bool include_cabin) {
  auto& screens = *impl_;
  auto& panels = screens.panels;
  auto& batch = screens.batch;
  const auto& hands = desk.hands();
  const auto placed = [&](const surface& face) {
    surface result = face;
    result.top_left = glm::vec3(cabin_to_view_frame * glm::vec4(face.top_left, 1));
    result.across = glm::vec3(cabin_to_view_frame * glm::vec4(face.across, 0));
    result.down = glm::vec3(cabin_to_view_frame * glm::vec4(face.down, 0));
    return result;
  };
  const auto& crew = state.crew;
  const auto facing = [&](const surface& face) {
    return include_cabin && glm::dot(eye - face.top_left, face.normal()) > 0;
  };
  const bool fullscreen = include_cabin && !overview && !crew.remote && crew.focused == station_id::captain;
  const float aspect = float(std::max(width, 1u)) / float(std::max(height, 1u));
  // The captain's console of the operator covers its part of the viewport with as many pixels as it covers.
  const float console_height = std::max(1.0f, std::round(layout::captain_view_scale(aspect).y * float(height)));
  const glm::vec2 console_size{std::round(console_height * layout::console().aspect), console_height};
  const auto window_size = [&](const station_id post) {
    return fullscreen && post == station_id::captain ? console_size
                                                      : panel_size(station_surface(post), post_panel_height(post));
  };

  // The operator's Lua panel gets the pointer only when it is in sight; a press made while it is not reaches no one.
  const auto pointer = desk.take_pointer();
  const auto focus = pointer ? pointer->post : station_id::none;
  const bool operating = pointer && !overview && (fullscreen || facing(station_surface(focus)));
  if (operating) {
    const auto size = window_size(focus);
    panels.begin(focus, visage::world_ui_pointer{pointer->cursor * size, pointer->left, pointer->right});
  } else {
    panels.begin(focus, std::nullopt);
  }
  std::vector<command> sent;
  const auto draw_panel = [&](const surface& face) {
    const auto size = window_size(face.id);
    panels.draw(face.id, size, visage::place_on_surface(placed(face), size), state, operating && face.id == focus, sent);
  };
  const auto native = [&](const display draw) {
    return [&state, &hands, draw](const canvas& ui) { draw(ui, state, hands); };
  };
  if (fullscreen) {
    screens.refresh_sonars(graphics, state, sonar);
    panels.set_sonar_ready(screens.sonar_sample.has_value());
    screens.add_screen(aspect, glm::vec2(1), height, "console_background", hands, native(draw_console_backdrop), false);
    panels.draw(station_id::captain, console_size, visage::place_on_screen(layout::captain_view_scale(aspect), console_size),
                state, operating, sent);
  } else {
    // Passers-by see the captain's console on the post, with the same sonar pictures as the operator.
    if (facing(station_surface(station_id::captain))) screens.refresh_sonars(graphics, state, sonar);
    else screens.hide(graphics);
    panels.set_sonar_ready(screens.sonar_sample.has_value());
    for (const auto& face : stations()) {
      if (!facing(face)) continue;
      if (panels.has(face.id)) draw_panel(face);
    }
    if (!overview && crew.remote)
      screens.add_surface(placed(optic_glass), "optic_glass", hands, native(draw_optic), true, true);
  }
  if (pointer) desk.submit(pointer->post, sent);
  panels.panels().convert(width, height);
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
