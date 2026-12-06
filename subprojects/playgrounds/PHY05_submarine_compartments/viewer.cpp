#include "viewer.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <iostream>
#include <numbers>
#include <span>
#include <vector>

#include <glm/ext/matrix_transform.hpp>

#include "devils_engine/input/core.h"
#include "devils_engine/input/events.h"
#include "devils_engine/painter/auxiliary.h"
#include "devils_engine/painter/graphics_base.h"
#include "devils_engine/painter/system_info.h"
#include "devils_engine/painter/vulkan_header.h"
#include "devils_engine/playground/frame_pacer.h"
#include "devils_engine/playground/free_camera.h"
#include "devils_engine/playground/render_resources.h"
#include "devils_engine/utils/error.h"

#include "lab.h"

namespace devils_engine::phy05 {
namespace {

constexpr float pi = std::numbers::pi_v<float>;
constexpr std::array input_bindings{
  std::pair{"forward", "key_w"}, std::pair{"back", "key_s"}, std::pair{"left", "key_a"}, std::pair{"right", "key_d"},
  std::pair{"rise", "space"}, std::pair{"sink", "key_z"}, std::pair{"crouch", "left_control"},
  std::pair{"use", "key_e"}, std::pair{"damage", "key_j"}, std::pair{"repair", "key_k"},
  std::pair{"cutaway", "key_v"}, std::pair{"skin", "key_b"}, std::pair{"reset", "key_r"},
  std::pair{"deck", "key_m"}, std::pair{"map", "key_p"}, std::pair{"section", "key_c"}, std::pair{"lamp", "key_f"}, std::pair{"exit", "escape"}
};

void key_callback(GLFWwindow*, const int, const int scancode, const int state, const int) noexcept {
  input::events::update_key(scancode, state);
}

void input_error(const int code, const char* message) noexcept {
  std::cerr << "PHY05 input " << code << ": " << message << '\n';
}

struct keys {
  std::array<bool, input_bindings.size()> previous{};
  std::array<bool, input_bindings.size()> now{};

  void sample() {
    previous = now;
    for (size_t i = 0; i < now.size(); ++i) {
      now[i] = input::events::is_pressed(input_bindings[i].first);
    }
  }

  bool edge(const std::string_view id) const {
    for (size_t i = 0; i < now.size(); ++i) {
      if (input_bindings[i].first == id) return now[i] && !previous[i];
    }
    return false;
  }
};

glm::vec3 gl(const Vec3 value) {
  return {value.GetX(), value.GetY(), value.GetZ()};
}

Vec3 jp(const glm::vec3& value) {
  return {value.x, value.y, value.z};
}

struct vertex {
  glm::vec4 position;
  glm::vec4 color;
};
static_assert(sizeof(vertex) == 32);

glm::vec3 tint(const uint32_t rgb) {
  return glm::vec3((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255) / 255.0f;
}

struct vulkan_handles {
  painter::created_instance instance;
  painter::created_device device;
  VkSurfaceKHR surface = VK_NULL_HANDLE;

  ~vulkan_handles() {
    if (device.device) vk::Device(device.device).destroy();
    if (surface) vk::Instance(instance.instance).destroy(surface);
    painter::destroy_debug_messenger(instance.instance, instance.messenger);
    if (instance.instance) vk::Instance(instance.instance).destroy();
  }
};

class renderer {
public:
  renderer(GLFWwindow* window, const bool validation) {
    constexpr std::string_view graph_name = "phy05_room";
    gpu.instance = painter::create_instance({.app_name = "PHY05 Submarine Compartments", .validation = validation});
    const auto surface_status = input::create_window_surface(gpu.instance.instance, window, nullptr, &gpu.surface);
    if (surface_status != VK_SUCCESS) utils::error{}("PHY05: Vulkan surface creation returned {}", surface_status);
    painter::system_info system(gpu.instance.instance);
    system.check_devices_surface_capability(gpu.surface);
    const auto physical = system.choose_physical_device();
    gpu.device = painter::create_device(gpu.instance.instance, physical, true, "PHY05 viewer");
    render = std::make_unique<painter::graphics_base>(
      gpu.instance.instance, gpu.device.device, physical.handle, painter::presentation_engine_type::main);
    render->create_allocator();
    render->create_command_pool(gpu.device.queues.graphics);
    render->create_descriptor_pool();
    render->set_startup_graph(std::string(graph_name));
    auto config = resources.prepare(*render);
    if (render->commit_parsed_resources(config) != 0) utils::error{}("PHY05: could not commit graph '{}'", graph_name);
    render->set_present_mode(painter::physical_device_present_mode::values::mailbox,
                            painter::physical_device_present_mode::values::immediate);
    std::tie(width, height) = input::framebuffer_size(window);
    render->set_surface(gpu.surface, width, height);
    render->resize_viewport(width, height);
    render->populate_constant_default_values();
    const auto graph = render->find_render_graph(graph_name);
    if (graph == painter::invalid_resource_slot) utils::error{}("PHY05: missing graph '{}'", graph_name);
    render->change_render_graph(graph);
    context.base = render.get();
  }

  ~renderer() {
    VULKAN_HPP_DEFAULT_DISPATCHER.vkDeviceWaitIdle(gpu.device.device);
  }

  bool draw(const glm::mat4& view, const uint32_t new_width, const uint32_t new_height,
            const std::span<const vertex> vertices, const uint32_t solid, const uint32_t water) {
    if (new_width == 0 || new_height == 0) return false;
    if (new_width != width || new_height != height || render->presentable_state_waiting_host_event()) {
      vk::Device(gpu.device.device).waitIdle();
      width = new_width;
      height = new_height;
      render->resize_viewport(width, height);
    }
    if (!render->can_draw()) return false;
    render->prepare_frame();
    if (!render->can_draw()) return false;
    auto projection = playground::infinite_reverse_z_projection(1.19f, float(width) / float(height), .035f);
    // The deck uses +Z forward, +X starboard. The shared RH view has the opposite screen right.
    projection[0][0] *= -1;
    const auto vp = projection * view;
    upload("camera_buffer", &vp, sizeof(vp));
    upload("scene_vertices", vertices.data(), vertices.size_bytes());
    const auto command = [&](const std::string_view id, const uint32_t first, const uint32_t count) {
      const auto slot = render->find_constant(id);
      if (slot == painter::invalid_resource_slot) utils::error{}("PHY05: missing draw constant '{}'", id);
      render->write_constant_data(slot, VkDrawIndirectCommand{count, 1, first, 0});
    };
    command("room_draw", 0, solid);
    command("water_draw", solid, water - solid);
    command("collider_draw", water, uint32_t(vertices.size()) - water);
    render->update_event();
    context.prepare();
    context.draw();
    render->submit_frame();
    return true;
  }

private:
  void upload(const std::string_view id, const void* source, const size_t bytes) {
    const auto slot = render->find_resource(id);
    if (slot == painter::invalid_resource_slot) utils::error{}("PHY05: missing buffer '{}'", id);
    const auto frame = render->get_current_buffer_resource_frame(slot);
    if (frame.mapped == nullptr || bytes > frame.sub.size)
      utils::error{}("PHY05: buffer '{}' has {} bytes, request {}", id, frame.sub.size, bytes);
    std::memcpy(static_cast<char*>(frame.mapped) + frame.sub.offset, source, bytes);
  }

  vulkan_handles gpu;
  playground::render_resources resources{PHY05_RESOURCES};
  std::unique_ptr<painter::graphics_base> render;
  painter::graphics_ctx context;
  uint32_t width = 0;
  uint32_t height = 0;
};

struct scene {
  const boat_layout& layout;
  std::vector<vertex> vertices;
  bool cutaway = false;
  bool skin = false;
  bool remote = false;
  bool lamp = false;
  bool lower = false;
  bool section = false;
  bool map = false;
  size_t map_deck = 0;
  Vec3 eye = Vec3::sZero();

  void point(const Vec3 value, const glm::vec4& color) {
    vertices.push_back({glm::vec4(gl(value), 1), color});
  }

  void quad(const Vec3 a, const Vec3 b, const Vec3 c, const Vec3 d, const glm::vec4& color) {
    for (const auto p : {a, b, c, a, c, d}) {
      point(p, color);
    }
  }

  void append(const box& shape, const bool grid = false) {
    static const std::array corners{
      Vec3(-1, -1, -1), Vec3(1, -1, -1), Vec3(1, -1, 1), Vec3(-1, -1, 1),
      Vec3(-1, 1, -1), Vec3(1, 1, -1), Vec3(1, 1, 1), Vec3(-1, 1, 1)
    };
    constexpr std::array<std::array<size_t, 4>, 6> faces{{
      {0, 1, 2, 3}, {7, 6, 5, 4}, {0, 4, 5, 1}, {1, 5, 6, 2}, {2, 6, 7, 3}, {3, 7, 4, 0}
    }};
    std::array<Vec3, corners.size()> p;
    for (size_t i = 0; i < p.size(); ++i) {
      p[i] = shape.centre + shape.rotation * (corners[i] * shape.half);
    }
    for (const auto& [a, b, c, d] : faces) {
      const auto normal = (p[b] - p[a]).Cross(p[c] - p[a]).Normalized();
      const float distance = (shape.centre - eye).Length();
      const float fill = lamp ? .34f / (1 + .16f * distance * distance) : 0.0f;
      const float shade = .53f + .35f * std::max(0.0f, normal.Dot(Vec3(-.43f, .82f, .36f))) + fill;
      quad(p[a], p[b], p[c], p[d], glm::vec4(tint(shape.rgb) * shade, grid && normal.GetY() > .9f ? 1 : 0));
    }
  }

  void segment(const Vec3 a, const Vec3 b, const uint32_t rgb, const float opacity = .72f) {
    const auto color = glm::vec4(tint(rgb), -opacity);
    point(a, color);
    point(b, color);
  }

  void rectangle(const float x0, const float x1, const float z0, const float z1, const float y, const glm::vec4& color) {
    quad({x0, y, z0}, {x0, y, z1}, {x1, y, z1}, {x1, y, z0}, color);
  }

  void polygon(const std::span<const Vec3> contour, const float y, const glm::vec4& color) {
    const auto at = [&](Vec3 p) {
      p.SetY(y);
      return p;
    };
    for (size_t i = 2; i < contour.size(); ++i) {
      point(at(contour[0]), color);
      point(at(contour[i - 1]), color);
      point(at(contour[i]), color);
    }
  }

  bool draw_plan(renderer& render, const lab& simulation, const uint32_t width, const uint32_t height) {
    const auto& deck = layout.decks[map_deck];
    for (const auto& area : deck.rooms) {
      const auto& room = layout.compartments[size_t(area.room)];
      const bool wet = room.floor + simulation.level(area.room) > deck.level + .02f;
      polygon(area.contour, 0, glm::vec4(tint(wet ? 0x35758a : room.color), 0));
    }
    const auto solids = uint32_t(vertices.size());
    for (const auto& area : deck.rooms) {
      for (size_t i = 0; i < area.contour.size(); ++i) {
        segment(area.contour[i], area.contour[(i + 1) % area.contour.size()], 0xa9c8c5, .9f);
      }
    }
    for (size_t i = 0; i < layout.passages.size(); ++i) {
      const auto& door = layout.passages[i];
      if (std::abs(door.centre.GetY() - deck.level) > .12f) continue;
      auto at = door.centre;
      at.SetY(0);
      const auto half = (door.normal == axis::x ? Vec3::sAxisZ() : Vec3::sAxisX()) * (door.width / 2);
      segment(at - half, at + half, simulation.opened(passage(i)) ? 0x9aca9d : 0xe4b46c, 1);
    }
    const auto repair_mark = [&](const repair_access& access, const uint32_t color) {
      auto mark = access.feet;
      mark.SetY(0);
      const auto forward = Vec3::sAxisZ() * .20f;
      const auto right = Vec3::sAxisX() * .20f;
      segment(mark + forward, mark + right, color, 1);
      segment(mark + right, mark - forward, color, 1);
      segment(mark - forward, mark - right, color, 1);
      segment(mark - right, mark + forward, color, 1);
      segment(mark - forward, mark + forward, color, 1);
    };
    for (size_t i = 0; i < layout.patches.size(); ++i) {
      const auto& entry = layout.patches[i];
      const auto damage = simulation.damage(patch(i));
      if (!entry.access || entry.access->deck != map_deck || damage == 0) continue;
      repair_mark(*entry.access, damage == 1 ? 0xffcd73u : 0xff745cu);
    }
    for (size_t i = 0; i < layout.devices.size(); ++i) {
      const auto& item = layout.devices[i];
      if (item && item->access && item->access->deck == map_deck && simulation.needs_repair(device(i)))
        repair_mark(*item->access, 0xffcd73u);
    }
    const auto& hull = *layout.imported_shell;
    const auto centre = (hull.min + hull.max) / 2;
    const auto span = hull.max - hull.min;
    const auto aspect = float(std::max(1u, width)) / float(std::max(1u, height));
    const float distance = 1.02f * std::max(span.GetX() / aspect, span.GetZ());
    const auto view = glm::lookAtRH(glm::vec3(centre.GetX(), distance, centre.GetZ()),
                                   glm::vec3(centre.GetX(), 0, centre.GetZ()), glm::vec3(0, 0, 1));
    return render.draw(view, width, height, vertices, solids, solids);
  }

  void shell(const bool wire) {
    for (const auto& face : layout.shell) {
      const auto& [a, b, c, d] = face;
      if (wire) {
        const auto cased = [&](const Vec3 p) { return p * layout.fairing_scale; };
        const bool lounge = a.GetX() < 0 && a.GetY() > 0 && a.GetZ() <= layout.section_z && b.GetZ() >= layout.section_z;
        const auto color = lounge ? 0xa9d9b9u : 0x77a3b4u;
        segment(cased(a), cased(b), color, lounge ? .57f : .18f);
        segment(cased(a), cased(d), color, lounge ? .57f : .18f);
        continue;
      }
      if (cutaway && std::max({a.GetY(), b.GetY(), c.GetY(), d.GetY()}) > (lower ? layout.lower_floor : .02f)) continue;
      const auto normal = (b - a).Cross(d - a).NormalizedOr(Vec3::sAxisY());
      const bool lounge = a.GetX() < 0 && a.GetY() >= -.01f && a.GetZ() <= layout.section_z && b.GetZ() >= layout.section_z;
      const auto rgb = lounge ? 0x689384u : 0x486775u;
      const float shade = .64f + .24f * std::abs(normal.Dot(Vec3(.4f, .68f, .28f)));
      quad(a, b, c, d, glm::vec4(tint(rgb) * shade, 0));
    }
  }

  bool draw_section(renderer& render, const uint32_t width, const uint32_t height) {
    const float z = layout.section_z;
    if (layout.imported_shell) {
      for (const auto& face : layout.shell) {
        std::vector<Vec3> hits;
        for (size_t i = 0; i < face.size(); ++i) {
          const auto a = face[i], b = face[(i + 1) % face.size()];
          if ((a.GetZ() < z) == (b.GetZ() < z)) continue;
          hits.push_back(a + (b - a) * ((z - a.GetZ()) / (b.GetZ() - a.GetZ())));
        }
        if (hits.size() >= 2) segment(hits[0], hits[1], 0xa8c8ca, 1);
      }
      const auto centre = (layout.imported_shell->min + layout.imported_shell->max) / 2;
      const auto view = glm::lookAtRH(glm::vec3(centre.GetX(), centre.GetY(), z - 2 * layout.radius),
                                     glm::vec3(centre.GetX(), centre.GetY(), z), glm::vec3(0, 1, 0));
      return render.draw(view, width, height, vertices, 0, 0);
    }
    const float hull_radius = layout.shell_radius(z);
    const auto radial = [&](const float angle) { return Vec3(hull_radius * std::cos(angle), hull_radius * std::sin(angle), z); };
    for (int i = 0; i < 64; ++i) {
      const bool lounge = i >= 16 && i < 32;
      segment(radial(2 * pi * float(i) / 64), radial(2 * pi * float(i + 1) / 64),
              lounge ? 0xb2e0b8u : 0x7996a0u, 1.0f);
    }
    segment({-hull_radius, 0, z}, {hull_radius, 0, z}, 0xe0bf87, .88f);
    if (layout.lower_floor < 0) {
      const float beam = layout.beam_at(z, layout.lower_floor);
      segment({-beam, layout.lower_floor, z}, {beam, layout.lower_floor, z}, 0x7796ab, .78f);
    }
    for (const float x : {-layout.section_wall, layout.section_wall}) {
      segment({x, 0, z}, {x, layout.section_headroom, z}, 0x99b2b0, .83f);
    }
    segment({0, 0, z}, {0, 1.10f, z}, 0x93c799, 1);
    segment({0, 0, z}, {1.10f, 0, z}, 0xe4a26e, 1);
    const auto view = glm::lookAtRH(glm::vec3(0, .30f, z - 1.95f * layout.radius), glm::vec3(0, .30f, z), glm::vec3(0, 1, 0));
    return render.draw(view, width, height, vertices, 0, 0);
  }

  void draw_aperture_solid(const damage_aperture& aperture, const uint8_t stage, const lab& simulation) {
    if (aperture.kind == aperture_kind::plating) {
      for (const auto& panel : aperture.solid(stage)) {
        append(panel);
      }
      if (stage == last_damage_stage) return;
      for (size_t edge = 0; edge < aperture.neighbours.size(); ++edge) {
        const auto neighbour = aperture.neighbours[edge];
        if (!neighbour) continue;
        const bool torn = simulation.damage(*neighbour) == last_damage_stage;
        const bool vertical = edge < 2;
        const float sign = edge % 2 == 0 ? -1.0f : 1.0f;
        const auto& tile = aperture.inset;
        const Vec3 across = (vertical ? Vec3::sAxisZ() : Vec3::sAxisY()) * sign;
        const Vec3 along = vertical ? Vec3::sAxisY() : Vec3::sAxisZ();
        const float span = vertical ? tile.half.GetY() : tile.half.GetZ();
        const float offset = vertical ? tile.half.GetZ() : tile.half.GetY();
        const float width = std::min(offset * .24f, torn ? .044f : .007f);
        const auto color = glm::vec4(tint(torn ? 0x8b694d : 0x384e58), 0);
        for (const float face : {-1.0f, 1.0f}) {
          const auto c = tile.centre + across * offset + Vec3(face * (tile.half.GetX() + .001f), 0, 0);
          quad(c - along * span, c + along * span, c + along * span - across * width,
            c - along * span - across * width, color);
          if (torn) {
            const auto peak = c + along * (span * .46f) - across * (width * 1.6f);
            point(c - across * width, color);
            point(peak, color);
            point(c + along * (span * .75f) - across * width, color);
          }
        }
      }
      return;
    }
    const auto& rim = aperture.inset;
    for (const float side : {-1.0f, 1.0f}) {
      append({rim.centre + Vec3(0, side * rim.half.GetY(), 0), {.095f, .024f, rim.half.GetZ() + .024f}, 0x263d49});
      append({rim.centre + Vec3(0, 0, side * rim.half.GetZ()), {.095f, rim.half.GetY(), .024f}, 0x263d49});
    }
  }

  void draw_aperture_water(const damage_aperture& aperture, const uint8_t stage, const float flow, const uint64_t tick) {
    if (aperture.kind == aperture_kind::glass) {
      for (const auto& pane : aperture.solid(stage)) {
        const auto c = pane.centre;
        const auto y = Vec3::sAxisY() * pane.half.GetY();
        const auto z = Vec3::sAxisZ() * pane.half.GetZ();
        quad(c - y - z, c + y - z, c + y + z, c - y + z, glm::vec4(tint(pane.rgb), stage == 0 ? -.25f : -.37f));
      }
      if (stage == 1) {
        const auto c = aperture.inset.centre + Vec3(aperture.inward_x * .003f, 0, 0);
        const auto color = glm::vec4(tint(0xcfe6e9), -.83f);
        for (const auto offset : {Vec3(0, .22f, .16f), Vec3(0, -.20f, -.17f), Vec3(0, -.12f, .29f),
                                  Vec3(0, .13f, -.28f), Vec3(0, .025f, .28f)}) {
          const Vec3 line(0, -offset.GetZ(), offset.GetY());
          const auto edge = line.Normalized() * .006f;
          quad(c - edge, c + edge, c + offset + edge * .40f, c + offset - edge * .40f, color);
        }
      }
    }
    if (flow <= 0) return;
    auto mouth = aperture.inset.centre;
    const auto& opening = aperture.stages[stage];
    const float low = mouth.GetY() - opening.height / 2;
    const float high = std::min(mouth.GetY() + opening.height / 2, layout.outer_water);
    mouth.SetY(std::lerp(low, high, .72f));
    mouth.SetX(mouth.GetX() + aperture.inward_x * .015f);
    const float width = std::min(opening.width * .46f, .49f);
    const float reach = std::clamp(flow * 1.2f, .19f, 1.60f);
    const float seconds = float(tick % 6000) * tick_seconds;
    for (const float phase : {0.0f, .34f, .67f}) {
      const float u = std::fmod(seconds * 2.9f + phase, 1.0f);
      const float v = std::min(1.0f, u + .26f);
      const auto at = [&](const float t) {
        return mouth + Vec3(aperture.inward_x * reach * t, -reach * .38f * t * t, 0);
      };
      const auto start = at(u), end = at(v);
      const auto a = Vec3::sAxisZ() * width * (1 + .28f * u);
      const auto b = Vec3::sAxisZ() * width * (1 + .28f * v);
      const auto color = glm::vec4(tint(0x77cadd), -.65f * (1 - .78f * u));
      quad(start - a, end - b, end + b, start + a, color);
      const auto thickness = Vec3::sAxisY() * std::min(opening.height * .10f, .085f);
      quad(start - thickness, end - thickness, end + thickness, start + thickness, color);
    }
  }

  bool draw(renderer& render, const lab& simulation, const glm::mat4& view, const Vec3 direction, const uint32_t width,
            const uint32_t height, const std::optional<target> aimed) {
    vertices.clear();
    if (map) return draw_plan(render, simulation, width, height);
    if (cutaway && section) return draw_section(render, width, height);
    shell(false);
    for (const auto& fixture : simulation.fixtures()) {
      if (cutaway && (fixture.roof || (lower ? fixture.centre.GetY() > -.16f : fixture.centre.GetY() < -.16f ||
                                             fixture.centre.GetY() > layout.section_headroom + .12f))) continue;
      append(fixture, fixture.centre.GetY() <= 0);
    }
    for (size_t i = 0; i < layout.compartments.size(); ++i) {
      const auto& room = layout.compartments[i];
      if (room.mesh) continue;
      if (layout.ladder && room.floor >= 0 &&
          layout.ladder->min.GetX() < room.x_max && layout.ladder->max.GetX() > room.x_min &&
          layout.ladder->min.GetZ() < room.z_max && layout.ladder->max.GetZ() > room.z_min) continue;
      if (!room.in_hull && room.x_max - room.x_min > 5) continue;
      if (cutaway && lower != (room.floor < 0)) continue;
      const float beam = room.in_hull ? std::min(layout.beam_at(room.z_min, room.floor), layout.beam_at(room.z_max, room.floor)) : 20.0f;
      rectangle(std::max(room.x_min, -beam) + .09f, std::min(room.x_max, beam) - .09f,
                room.z_min + .09f, room.z_max - .09f, room.floor + .004f, glm::vec4(tint(room.color), 1));
    }
    for (size_t i = 0; i < layout.passages.size(); ++i) {
      const auto& door = layout.passages[i];
      if (cutaway && lower != (door.centre.GetY() < -.16f)) continue;
      if (cutaway && door.normal == axis::y) continue;
      auto slab = door.shutter();
      if (!simulation.opened(passage(i))) append(slab);
      if (door.normal == axis::y) {
        slab.centre += Vec3(door.width / 2 + .05f, 0, 0);
        slab.half.SetX(.045f);
      } else {
        slab.centre = door.centre + Vec3(0, door.clearance + .055f, 0);
        slab.half.SetY(.045f);
      }
      slab.rgb = simulation.opened(passage(i)) ? 0x8bbb89 : 0xd9a365;
      append(slab);
    }

    if (!cutaway || !lower) {
      for (size_t i = 0; i < layout.patches.size(); ++i) {
        if (const auto& aperture = layout.patches[i].aperture) {
          draw_aperture_solid(*aperture, simulation.damage(patch(i)), simulation);
          continue;
        }
        auto mark = simulation.hull_marker(patch(i));
        append(mark);
        for (uint8_t n = 0; n < simulation.damage(patch(i)); ++n) {
          auto rib = mark;
          rib.centre += mark.rotation * Vec3(0, 0, -.19f + n * .19f);
          rib.half.SetZ(.020f);
          rib.half.SetX(rib.half.GetX() + .012f);
          rib.rgb = 0x50433f;
          append(rib);
        }
      }
      for (uint8_t i = 0; i < layout.devices.size(); ++i) {
        if (!layout.devices[i]) continue;
        const auto id = device(i);
        if (remote && id == device::head) continue;
        const auto mark = simulation.device_marker(id);
        append(mark);
        if (id == device::head) {
          box glass{mark.centre + mark.rotation * Vec3(.32f, .015f, 0), {.031f, .11f, .14f},
                    simulation.light() ? 0xf0e1b3u : 0x294751u, mark.rotation};
          append(glass);
        } else {
          const float side = mark.centre.GetZ() < 0 || id == device::optics ? 1.0f : -1.0f;
          const auto face = mark.centre + Vec3(.35f * mark.half.GetX(), .62f * mark.half.GetY(),
                                              side * (mark.half.GetZ() + .018f));
          append({face, {.033f, .028f, .018f}, simulation.running(id) ? 0xa7da9au : 0xde8260u});
        }
      }
      for (const auto& lamp : layout.indicators) {
        append({lamp.centre, {.30f, .04f, .13f}, simulation.running(lamp.source) ? 0xd4d6a0u : 0x4b4b43u});
      }
    }
    const auto crate = simulation.cargo();
    if (!cutaway || lower == (crate.centre.GetY() < -.12f)) append(crate);
    if (cutaway && lower == (simulation.feet().GetY() < -.12f)) {
      const float height = simulation.crouched() ? .77f : 1.52f;
      append({simulation.feet() + Vec3(0, height / 2, 0), {.22f, height / 2, .22f}, 0xe7ad66});
    }
    const auto solids = uint32_t(vertices.size());

    const glm::vec4 water(tint(0x3daabf), -.40f);
    for (size_t i = 0; i < layout.compartments.size(); ++i) {
      const auto& room = layout.compartments[i];
      const float depth = simulation.level(region(i));
      if (depth <= .01f || (cutaway && lower != (room.floor < 0))) continue;
      const float y = room.floor + depth;
      if (room.mesh) {
        polygon(room.mesh->section(y), y, water);
        continue;
      }
      const float beam = room.in_hull ? std::min(layout.beam_at(room.z_min, y), layout.beam_at(room.z_max, y)) : 20.0f;
      const float left = std::max(-beam, room.x_min);
      const float right = std::min(beam, room.x_max);
      if (left < right) rectangle(left, right, room.z_min, room.z_max, y, water);
    }
    if (!cutaway || !lower) {
      const auto pool = [&](const bounds& area) {
        rectangle(area.min.GetX(), area.max.GetX(), area.min.GetZ(), area.max.GetZ(), layout.outer_water, water);
      };
      bool explicit_water = false;
      for (const auto& zone : layout.media) {
        if (zone.medium != region::outside) continue;
        pool(zone.area);
        explicit_water = true;
      }
      if (!explicit_water && layout.pool) pool(*layout.pool);
      for (size_t i = 0; i < layout.patches.size(); ++i) {
        if (const auto& aperture = layout.patches[i].aperture)
          draw_aperture_water(*aperture, simulation.damage(patch(i)), simulation.inflow(patch(i)), simulation.tick());
      }
    }
    const auto waters = uint32_t(vertices.size());

    if (cutaway && skin) shell(true);
    if (!cutaway) {
      const auto p = eye + direction * .15f;
      const auto right = direction.Cross(Vec3::sAxisY()).Normalized();
      const auto up = right.Cross(direction);
      const auto rgb = aimed ? 0xf6cb7b : 0xc9d7d5;
      segment(p - .0025f * right, p + .0025f * right, rgb, .9f);
      segment(p - .0025f * up, p + .0025f * up, rgb, .9f);
    }
    return render.draw(view, width, height, vertices, solids, waters);
  }
};

std::string status(const lab& simulation, const scene& visual, const boat_layout& layout,
                   const std::optional<target> selected,
                   const std::string_view response) {
  if (visual.map) {
    const auto& deck = layout.decks[visual.map_deck];
    std::string repairs;
    for (size_t i = 0; i < layout.patches.size(); ++i) {
      const auto& location = layout.patches[i];
      const auto damage = simulation.damage(patch(i));
      if (!location.access || location.access->deck != visual.map_deck || damage == 0) continue;
      if (!repairs.empty()) repairs += ", ";
      repairs += std::format("{} [{}/{}]", location.name, damage, last_damage_stage);
    }
    for (size_t i = 0; i < layout.devices.size(); ++i) {
      const auto& item = layout.devices[i];
      if (!item || !item->access || item->access->deck != visual.map_deck || !simulation.needs_repair(device(i))) continue;
      if (!repairs.empty()) repairs += ", ";
      repairs += item->name;
    }
    return std::format("{} | {} | {} | M next deck / P walk", layout.name, deck.name,
                       repairs.empty() ? "No repairs on this deck" : repairs);
  }
  const auto name = selected ? layout.name_of(*selected) : std::string_view("-");
  const auto stance = simulation.immersed() ? "SWIM" : simulation.crouched() ? "CROUCH" : "STAND";
  const auto view = visual.cutaway ? (visual.section ? "CROSS-SECTION: looking +Z" : visual.lower ? "LOWER DECK" : "MAIN DECK") :
    visual.remote ? "OPTICS" : simulation.on_ladder() ? "LADDER" : stance;
  const auto trace = [&]() {
    if (!selected) return std::string();
    if (selected->kind == target_kind::hull)
      return std::format(" {}/{}", simulation.damage(patch(selected->index)), last_damage_stage);
    if (selected->kind == target_kind::door)
      return std::string(simulation.opened(passage(selected->index)) ? " open" : " closed");
    if (selected->kind == target_kind::device && simulation.needs_repair(device(selected->index)))
      return std::string(" FAULT");
    return std::string();
  };
  const auto where = simulation.location();
  std::string_view wettest = "Peak";
  float peak = 0;
  for (size_t i = 0; i < layout.compartments.size(); ++i) {
    const float level = simulation.level(region(i));
    if (level <= peak) continue;
    peak = level;
    wettest = layout.compartments[i].name;
  }
  return std::format("{} | {} | {} | {}{} {} | water {:.2f} m | {} {:.2f} m | DOCK {} | OPT {}",
    layout.name, view, layout.region_name(where), name, trace(), response, simulation.level(where),
    wettest, peak, simulation.docked() ? "LATCH" : "FREE", simulation.optic_ready() ? "ON" : "OFF");
}

}

void run_viewer(const viewer_options& options, const boat_layout& layout) {
  input::init input_runtime(&input_error);
  const std::unique_ptr<GLFWwindow, decltype(&input::destroy)> window(
    input::create_window(1280, 760, "PHY05"), &input::destroy);
  if (!window) utils::error{}("PHY05: could not create window");
  input::events::init();
  input::events::clear_bindings();
  for (const auto& [id, key_name] : input_bindings) {
    const auto [key, scancode] = input::key_from_canonical(key_name);
    if (key < 0 || scancode < 0) utils::error{}("PHY05: cannot bind '{}' to '{}'", id, key_name);
    input::events::set_key(id, scancode, key);
  }
  input::set_window_callback(window.get(), &key_callback);
  input::set_cursor_input_mode(window.get(), DEVILS_ENGINE_INPUT_CURSOR_DISABLED);
  input::set_raw_mouse_motion(window.get());

  renderer render(window.get(), options.validation);
  auto simulation = std::make_unique<lab>(layout);
  scene visual{.layout = layout, .vertices = {}, .cutaway = options.cutaway || options.section, .skin = options.cutaway,
               .section = options.section, .map = options.deck.has_value(), .map_deck = options.deck.value_or(0)};
  visual.vertices.reserve(24'000);
  playground::free_camera camera;
  camera.yaw = pi / 2;
  float optic_goal = 0;
  keys buttons;
  auto [last_x, last_y] = input::cursor_pos(window.get());
  auto last_time = std::chrono::steady_clock::now();
  playground::frame_pacer pacer(60);
  std::string_view response;
  uint64_t response_until = 0;
  uint32_t frames = 0;
  double elapsed = 0;
  bool flashlight = false;
  while (!input::should_close(window.get())) {
    input::poll_events();
    const auto now = std::chrono::steady_clock::now();
    const double dt = options.frames ? 1.0 / 60 : std::min(std::chrono::duration<double>(now - last_time).count(), .1);
    last_time = now;
    input::events::update(size_t(dt * 1'000'000));
    buttons.sample();
    if (buttons.edge("exit")) {
      if (!visual.remote) break;
      visual.remote = false;
    }
    if (buttons.edge("reset")) {
      simulation = std::make_unique<lab>(layout);
      camera.yaw = pi / 2;
      camera.pitch = 0;
      optic_goal = 0;
      visual.remote = false;
      elapsed = 0;
      response_until = 0;
    }
    if (buttons.edge("map") && !layout.decks.empty()) {
      visual.map = !visual.map;
      visual.remote = false;
    }
    if (buttons.edge("cutaway")) {
      visual.map = false;
      visual.cutaway = !visual.cutaway;
    }
    if (buttons.edge("skin")) visual.skin = !visual.skin;
    if (buttons.edge("deck")) {
      if (visual.map) {
        visual.map_deck = (visual.map_deck + 1) % layout.decks.size();
      } else {
        visual.cutaway = true;
        visual.section = false;
        visual.lower = !visual.lower;
      }
    }
    if (buttons.edge("section")) {
      visual.map = false;
      visual.cutaway = true;
      visual.section = !visual.section;
    }
    if (buttons.edge("lamp") && !visual.remote) flashlight = !flashlight;
    const auto [x, y] = input::cursor_pos(window.get());
    if (visual.remote) {
      optic_goal = std::clamp(optic_goal + float(last_x - x) * .0022f, -.7f * pi, .7f * pi);
      simulation->set_optic_heading(optic_goal);
      if (buttons.edge("lamp")) simulation->operated({target_kind::device, uint8_t(device::light)}, action::use);
    } else if (!visual.cutaway && !visual.map) {
      camera.look({.look_delta = {float(last_x - x), float(y - last_y)}});
    }
    last_x = x;
    last_y = y;

    const auto axis = [](const std::string_view positive, const std::string_view negative) {
      return float(input::events::is_pressed(positive)) - float(input::events::is_pressed(negative));
    };
    const auto forward = Vec3(std::cos(camera.yaw), 0, std::sin(camera.yaw));
    const auto right = Vec3::sAxisY().Cross(forward);
    controls control;
    control.crouch = simulation->crouched();
    if (!visual.remote && !visual.cutaway && !visual.map) {
      control.motion = forward * axis("forward", "back") + right * axis("right", "left") +
                       Vec3(0, axis("rise", "sink"), 0);
      control.crouch = input::events::is_pressed("crouch");
    }
    elapsed += dt;
    constexpr double fixed_seconds = 1.0 / 60;
    while (elapsed >= fixed_seconds) {
      simulation->step(control);
      elapsed -= fixed_seconds;
    }
    if (!simulation->optic_ready()) visual.remote = false;

    const auto aim_direction = jp(camera.forward());
    std::optional<target> selected;
    if (!visual.cutaway && !visual.remote && !visual.map) selected = simulation->aim(simulation->eye(), aim_direction);
    if (selected) {
      const auto operate = [&](const std::string_view key, const action operation) {
        if (!buttons.edge(key)) return;
        const bool done = simulation->operated(*selected, operation);
        response = done ? "OK" : "BLOCKED";
        response_until = simulation->tick() + 100;
        if (done && operation == action::use && selected->kind == target_kind::device &&
            selected->index == uint8_t(device::optics)) {
          visual.remote = true;
          optic_goal = simulation->optic_heading();
        }
      };
      operate("use", action::use);
      operate("damage", action::damage);
      operate("repair", action::repair);
    }

    Vec3 direction = aim_direction;
    visual.eye = simulation->eye();
    if (visual.remote) {
      direction = {std::cos(simulation->optic_heading()), -.08f, std::sin(simulation->optic_heading())};
      direction = direction.Normalized();
      visual.eye = simulation->optic_pivot() + direction * .36f;
    }
    visual.lamp = visual.remote ? simulation->light() : flashlight && !visual.cutaway;
    const auto length = layout.radius + layout.parallel_half_length;
    const auto view = visual.cutaway ? glm::lookAtRH(glm::vec3(layout.radius * 1.1f, length * 1.69f, -length * 1.14f), glm::vec3(0, visual.lower ? layout.lower_floor : 0, 0), glm::vec3(0, 1, 0)) :
      glm::lookAtRH(gl(visual.eye), gl(visual.eye + direction), glm::vec3(0, 1, 0));
    const auto title = status(*simulation, visual, layout, selected, simulation->tick() < response_until ? response : "");
    if (title != input::window_title(window.get())) input::set_window_title(window.get(), title);
    const auto [width, height] = input::framebuffer_size(window.get());
    if (visual.draw(render, *simulation, view, direction, width, height, selected)) ++frames;
    if (options.frames && options.frames == frames) break;
    pacer.wait();
  }
  std::cout << "PHY05: " << frames << " frames, " << simulation->tick() << " ticks\n";
}

}
