#include "viewer.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <iostream>
#include <numbers>
#include <ranges>
#include <span>
#include <unordered_map>
#include <utility>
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
// Видимая толщина стенки в разрезах; около 7 px в поперечном сечении малой лодки.
constexpr float wall_thickness = .05f;
constexpr std::array input_bindings{
  std::pair{"forward", "key_w"}, std::pair{"back", "key_s"}, std::pair{"left", "key_a"}, std::pair{"right", "key_d"},
  std::pair{"rise", "space"}, std::pair{"sink", "key_z"}, std::pair{"crouch", "left_control"},
  std::pair{"use", "key_e"}, std::pair{"damage", "key_j"}, std::pair{"repair", "key_k"},
  std::pair{"cutaway", "key_v"}, std::pair{"skin", "key_b"}, std::pair{"reset", "key_r"},
  std::pair{"deck", "key_m"}, std::pair{"map", "key_p"}, std::pair{"section", "key_c"}, std::pair{"lamp", "key_f"},
  std::pair{"toss", "key_g"}, std::pair{"cut", "key_x"}, std::pair{"suit", "key_o"}, std::pair{"impact", "key_n"},
  std::pair{"fall", "key_q"}, std::pair{"edges", "key_l"}, std::pair{"exit", "escape"}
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

// Детерминированная доля [0, 1) для рисунка края: от номера ячейки и соли.
float noise(const uint32_t cell, const uint32_t salt) {
  uint64_t x = (uint64_t(cell) << 8 | salt) + 0x9e3779b97f4a7c15ull;
  x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
  x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
  return float((x ^ (x >> 31)) >> 40) / float(uint64_t(1) << 24);
}

// Лежит ли точка на границе четырёхугольника ячейки.
bool on_boundary(const Vec3 point, const std::array<Vec3, 4>& corners) {
  for (size_t e = 0; e < 4; ++e) {
    const auto a = corners[e], line = corners[(e + 1) % 4] - a;
    const float length = line.LengthSq();
    if (length < 1e-10f) continue;
    const float t = std::clamp((point - a).Dot(line) / length, 0.0f, 1.0f);
    if ((a + line * t - point).LengthSq() < 9e-6f) return true;
  }
  return false;
}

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
            const std::span<const vertex> vertices, const uint32_t solid, const uint32_t water,
            const std::optional<uint32_t> depth_lines = std::nullopt) {
    // Вершины по порядку: грани, вода, линии с глубиной (скрываются гранями), линии поверх всего.
    const uint32_t lines = depth_lines.value_or(water);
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
    command("line_draw", water, lines - water);
    command("collider_draw", lines, uint32_t(vertices.size()) - lines);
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
  // Сетка ячеек обшивки и рамки листов настила; трещины и швы рисуются и без них — это
  // состояние, а не рёбра модели.
  bool edges = true;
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

  // Срез стенки плоскостью, где координата `axis` равна `level`: полоса толщиной
  // `wall_thickness` от линии среза внутрь лодки, а у переборки — поровну в обе стороны.
  // Только вид: обшивка в модели и в коллизии — поверхность без толщины.
  void wall_cut(const std::span<const Vec3> outline, const uint32_t axis, const float level, Vec3 inward,
                const bool centred, const uint32_t rgb) {
    std::array<Vec3, 2> hits;
    size_t count = 0;
    for (size_t i = 0; i < outline.size() && count < hits.size(); ++i) {
      const auto a = outline[i], b = outline[(i + 1) % outline.size()];
      if ((a[axis] < level) == (b[axis] < level)) continue;
      hits[count++] = a + (b - a) * ((level - a[axis]) / (b[axis] - a[axis]));
    }
    if (count < hits.size()) return;
    inward.SetComponent(axis, 0);
    const auto across = inward.NormalizedOr(Vec3::sZero());
    if (across == Vec3::sZero()) {
      segment(hits[0], hits[1], rgb, 1);
      return;
    }
    const auto near = centred ? across * (-wall_thickness / 2) : Vec3::sZero();
    const auto far = near + across * wall_thickness;
    quad(hits[0] + near, hits[1] + near, hits[1] + far, hits[0] + far, glm::vec4(tint(rgb), 0));
  }

  // Срез обшивки и переборок из ячеек по состоянию (дыра — пусто): полосы, то есть грани.
  void plating_cut(const lab& simulation, const uint32_t axis, const float level, const uint32_t intact) {
    const auto& grid = layout.plating;
    for (size_t i = 0; i < grid.size(); ++i) {
      const auto state = simulation.state(tile(i));
      if (state == plating::holed) continue;
      const auto k = grid.corners(tile(i));
      wall_cut(k, axis, level, -grid.outward(tile(i)), grid.strip(tile(i)).outer != region::outside,
               state == plating::intact ? intact : 0xffcd73u);
    }
  }

  // Срез сплошных граней корпуса без сетки и палуб: у грани нет стороны «внутрь», поэтому это линия
  // и рисуется она в диапазоне линий, после граней.
  void shell_cut(const uint32_t axis, const float level, const uint32_t rgb) {
    for (const auto& face : layout.shell) {
      std::array<Vec3, 2> hits;
      size_t count = 0;
      for (size_t i = 0; i < face.size() && count < hits.size(); ++i) {
        const auto a = face[i], b = face[(i + 1) % face.size()];
        if ((a[axis] < level) == (b[axis] < level)) continue;
        hits[count++] = a + (b - a) * ((level - a[axis]) / (b[axis] - a[axis]));
      }
      if (count == hits.size()) segment(hits[0], hits[1], rgb, 1);
    }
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
    // Течь отмечается у своего места на обшивке, сдвинутой внутрь отсека.
    for (const auto& entry : simulation.leaks()) {
      if (std::ranges::none_of(deck.rooms, [&](const floor_outline& part) { return part.room == entry.inner; })) continue;
      auto inward = -entry.normal;
      inward.SetY(0);
      auto mark = entry.centre + (inward.LengthSq() > .01f ? inward.Normalized() * .3f : Vec3::sZero());
      mark.SetY(0);
      const float size = std::min(.3f, .06f + .02f * std::sqrt(float(entry.cells.size())));
      const auto color = entry.crack ? 0xffcd73u : 0xff5f4cu;
      segment(mark - Vec3(size, 0, 0), mark + Vec3(size, 0, 0), color, 1);
      segment(mark - Vec3(0, 0, size), mark + Vec3(0, 0, size), color, 1);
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

  // Контур наружной обшивки в разрезе: рёбра полос сетки, а без сетки — рёбра граней корпуса.
  void hull_outline() {
    const auto& grid = layout.plating;
    if (grid.size() == 0) return shell(true);
    for (const auto& strip : grid.strips) {
      if (strip.outer != region::outside) continue;
      const auto& [as, ae, bs, be] = strip.corners;
      segment(Vec3(as), Vec3(ae), 0x77a3b4u, .18f);
      segment(Vec3(as), Vec3(bs), 0x77a3b4u, .18f);
    }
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

  // Выносные части рисуются сплошными гранями своего цвета; в разрезе прячутся, как обшивка.
  void draw_appendages() {
    for (const auto& part : layout.appendages) {
      for (const auto& [a, b, c, d] : part.faces) {
        if (cutaway && std::max({a.GetY(), b.GetY(), c.GetY()}) > (lower ? layout.lower_floor : .02f)) continue;
        const auto normal = (b - a).Cross(c - a).NormalizedOr(Vec3::sAxisY());
        const float shade = .64f + .24f * std::abs(normal.Dot(Vec3(.4f, .68f, .28f)));
        quad(a, b, c, d, glm::vec4(tint(part.paint) * shade, 0));
      }
    }
  }

  // Кожух — целые треугольники цветом кожуха с плавным затенением по нормалям вершин. У сорванной
  // грани, соседней с целой, по общему ребру остаётся рваная кромка: зубцы листа неровной глубины
  // от номера грани и ребра. Сквозь прореху виден корпус.
  void draw_casing(const lab& simulation) {
    if (!layout.casing) return;
    const auto& casing = *layout.casing;
    const auto colour = tint(casing.paint);
    const auto lit = [&](const Vec3 normal, const float dim) {
      return glm::vec4(colour * (dim * (.6f + .26f * std::abs(normal.Dot(Vec3(.4f, .68f, .28f))))), 0);
    };
    const auto hidden = [&](const triangle& f) {
      return cutaway && std::max({f[0].GetY(), f[1].GetY(), f[2].GetY()}) > (lower ? layout.lower_floor : .02f);
    };
    const auto hash = [](uint32_t x) {
      x ^= x >> 16;
      x *= 0x7feb352du;
      x ^= x >> 15;
      x *= 0x846ca68bu;
      x ^= x >> 16;
      return float(x & 0xffffff) / float(0x1000000);
    };
    for (size_t i = 0; i < casing.faces.size(); ++i) {
      const auto& f = casing.faces[i];
      const auto& n = casing.normals[i];
      if (hidden(f)) continue;
      if (simulation.casing_intact(i)) {
        point(f[0], lit(n[0], 1));
        point(f[1], lit(n[1], 1));
        point(f[2], lit(n[2], 1));
        continue;
      }
      for (size_t c = 0; c < 3; ++c) {
        const auto other = casing.next[i][c];
        if (other < 0 || !simulation.casing_intact(size_t(other))) continue;
        const auto p = f[c], q = f[(c + 1) % 3], o = f[(c + 2) % 3];
        const auto np = n[c], nq = n[(c + 1) % 3], no = n[(c + 2) % 3];
        const int teeth = std::max(2, int(std::lround((q - p).Length() / .06f)));
        for (int k = 0; k < teeth; ++k) {
          const float u0 = float(k) / float(teeth), u1 = float(k + 1) / float(teeth);
          const float mid = (u0 + u1) / 2 + (hash(uint32_t(i * 3 + c) * 64 + uint32_t(k) * 2 + 1) - .5f) / float(teeth) * .6f;
          const float depth = .08f + .24f * hash(uint32_t(i * 3 + c) * 64 + uint32_t(k) * 2);
          const auto edge_point = [&](const float u) { return p + (q - p) * u; };
          const auto edge_normal = [&](const float u) { return (np + (nq - np) * u).NormalizedOr(np); };
          const auto tip = edge_point(mid) + (o - edge_point(mid)) * depth;
          const auto tip_normal = (edge_normal(mid) + (no - edge_normal(mid)) * depth).NormalizedOr(np);
          point(edge_point(u0), lit(edge_normal(u0), .92f));
          point(edge_point(u1), lit(edge_normal(u1), .92f));
          point(tip, lit(tip_normal, .92f));
        }
      }
    }
  }

  bool draw_section(renderer& render, const lab& simulation, const uint32_t width, const uint32_t height) {
    const float z = layout.section_z;
    if (layout.imported_shell) {
      const auto cross = [&](const std::span<const Vec3> outline, const uint32_t rgb) {
        std::vector<Vec3> hits;
        for (size_t i = 0; i < outline.size(); ++i) {
          const auto a = outline[i], b = outline[(i + 1) % outline.size()];
          if ((a.GetZ() < z) == (b.GetZ() < z)) continue;
          hits.push_back(a + (b - a) * ((z - a.GetZ()) / (b.GetZ() - a.GetZ())));
        }
        if (hits.size() >= 2) segment(hits[0], hits[1], rgb, 1);
      };
      plating_cut(simulation, 2, z, 0xa8c8ca);
      const auto solids = uint32_t(vertices.size());
      shell_cut(2, z, 0xa8c8ca);
      for (const auto& part : layout.appendages) {
        for (const auto& face : part.faces) cross(face, part.paint);
      }
      if (layout.casing) {
        for (size_t i = 0; i < layout.casing->faces.size(); ++i) {
          if (simulation.casing_intact(i)) cross(layout.casing->faces[i], layout.casing->paint);
        }
      }
      const auto centre = (layout.imported_shell->min + layout.imported_shell->max) / 2;
      const auto view = glm::lookAtRH(glm::vec3(centre.GetX(), centre.GetY(), z - 2 * layout.radius),
                                     glm::vec3(centre.GetX(), centre.GetY(), z), glm::vec3(0, 1, 0));
      return render.draw(view, width, height, vertices, solids, solids);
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

  void draw_aperture_solid(const damage_aperture& aperture, const uint8_t stage) {
    if (aperture.kind == aperture_kind::plating) {
      for (const auto& panel : aperture.solid(stage)) {
        append(panel);
      }
      return;
    }
    const auto& rim = aperture.inset;
    for (const float side : {-1.0f, 1.0f}) {
      append({rim.centre + Vec3(0, side * rim.half.GetY(), 0), {.095f, .024f, rim.half.GetZ() + .024f}, 0x263d49});
      append({rim.centre + Vec3(0, 0, side * rim.half.GetZ()), {.095f, rim.half.GetY(), .024f}, 0x263d49});
    }
  }

  bool hidden(const std::span<const Vec3> points) const {
    if (!cutaway) return false;
    float top = -1e9f;
    for (const auto p : points) {
      top = std::max(top, p.GetY());
    }
    return top > (lower ? layout.lower_floor : .02f);
  }

  // Удар, узор которого накрывает точку: у его дыр рваный край и лепестки.
  const impact_record* impact_at(const lab& simulation, const Vec3 point) const {
    for (const auto& entry : simulation.impacts()) {
      if ((point - entry.at).Length() <= entry.extent) return &entry;
    }
    return nullptr;
  }

  // Рваный край: целая ячейка у дыры от удара рисуется восьмиугольником (углы и середины сторон),
  // вершины, которые касаются дыры, оттянуты к центру ячейки на долю от её номера. Коллизия
  // остаётся по ячейкам.
  std::unordered_map<uint32_t, uint8_t> ragged_cells(const lab& simulation) const {
    const auto& grid = layout.plating;
    std::unordered_map<uint32_t, uint8_t> result;
    std::vector<tile> around;
    for (const auto& entry : simulation.leaks()) {
      if (entry.crack) continue;
      for (const auto cell : entry.cells) {
        if (!impact_at(simulation, grid.centre(cell))) continue;
        const auto hole = grid.corners(cell);
        grid.neighbours(cell, around);
        for (const auto other : around) {
          if (simulation.state(other) == plating::holed) continue;
          const auto k = grid.corners(other);
          uint8_t mask = 0;
          for (size_t i = 0; i < 4; ++i) {
            if (on_boundary(k[i], hole)) mask |= uint8_t(1u << i);
            if (on_boundary((k[i] + k[(i + 1) % 4]) / 2, hole)) mask |= uint8_t(16u << i);
          }
          if (mask) result[uint32_t(other)] |= mask;
        }
      }
    }
    return result;
  }

  // Смещения граней полосы: у переборки две грани по обе стороны от плоскости модели.
  static std::array<Vec3, 2> wall_sides(const plate_strip& strip, const Vec3 normal) {
    if (strip.outer == region::outside) return {Vec3::sZero(), Vec3::sZero()};
    return {normal * (-wall_thickness / 2), normal * (wall_thickness / 2)};
  }

  // Куда поднять метку ячейки над гранью: у обшивки внутрь лодки, у переборки на обе грани.
  std::vector<Vec3> cell_lifts(const tile cell) const {
    const auto& grid = layout.plating;
    const auto normal = grid.outward(cell);
    if (grid.strip(cell).outer == region::outside) return {-normal * .004f};
    return {normal * (wall_thickness / 2 + .004f), -normal * (wall_thickness / 2 + .004f)};
  }

  // Торцы переборки: ребро ячейки без соседа — край проёма, реза или дыры — закрывается полосой
  // между двумя гранями, чтобы в проёме стена была видна толщиной, а не линией.
  void draw_bulkhead_edges(const lab& simulation, const std::unordered_map<uint32_t, uint8_t>& ragged) {
    const auto& grid = layout.plating;
    const auto edge = glm::vec4(tint(0x3f5a66), 0);
    std::vector<tile> around;
    for (const auto& strip : grid.strips) {
      if (strip.outer == region::outside) continue;
      for (uint32_t i = 0; i < strip.cells; ++i) {
        const auto cell = tile(strip.first_cell + i);
        if (simulation.state(cell) == plating::holed) continue;
        const auto k = grid.corners(cell);
        if (hidden(k)) continue;
        const auto half = grid.outward(cell) * (wall_thickness / 2);
        grid.neighbours(cell, around);
        // У рваной ячейки торец идёт по её восьмиугольнику: где край оттянут от ребра, щель
        // до соседа тоже закрыта торцом.
        const auto found = ragged.find(uint32_t(cell));
        std::array<Vec3, 8> outline;
        for (size_t i = 0; i < 4; ++i) {
          outline[2 * i] = k[i];
          outline[2 * i + 1] = (k[i] + k[(i + 1) % 4]) / 2;
        }
        if (found != ragged.end()) outline = ragged_outline(cell, k, found->second);
        for (size_t side = 0; side < 4; ++side) {
          const auto p = k[side], q = k[(side + 1) % 4];
          if ((q - p).LengthSq() < 1e-8f) continue;
          const auto middle = (p + q) / 2;
          const bool joined = std::ranges::any_of(around, [&](const tile other) {
            return simulation.state(other) != plating::holed && on_boundary(middle, grid.corners(other));
          });
          const auto line = q - p;
          const auto off = [&](const Vec3 point) {
            const auto away = point - p;
            return (away - line * (away.Dot(line) / line.LengthSq())).LengthSq() > 1e-8f;
          };
          for (const size_t j : {2 * side, 2 * side + 1}) {
            const auto a = outline[j], b = outline[(j + 1) % 8];
            if (joined && !off(a) && !off(b)) continue;
            quad(a - half, b - half, b + half, a + half, edge);
          }
        }
      }
    }
  }

  // Восьмиугольник рваной ячейки: углы и середины сторон, касающиеся дыры, оттянуты к центру.
  static std::array<Vec3, 8> ragged_outline(const tile cell, const std::array<Vec3, 4>& k, const uint8_t mask) {
    const auto centre = (k[0] + k[1] + k[2] + k[3]) / 4;
    std::array<Vec3, 8> outline;
    for (size_t i = 0; i < 4; ++i) {
      const auto middle = (k[i] + k[(i + 1) % 4]) / 2;
      const float corner = mask & (1u << i) ? .2f + .4f * noise(uint32_t(cell), uint32_t(i)) : 0.0f;
      const float side = mask & (16u << i) ? .1f + .45f * noise(uint32_t(cell), uint32_t(4 + i)) : 0.0f;
      outline[2 * i] = k[i] + (centre - k[i]) * corner;
      outline[2 * i + 1] = middle + (centre - middle) * side;
    }
    return outline;
  }

  // Обшивка: подряд идущие ячейки одного состояния в ряду рисуются одним четырёхугольником.
  void draw_plating(const lab& simulation) {
    const auto& grid = layout.plating;
    constexpr std::array colors{0x486775u, 0x6f8c8au, 0x3c4f58u};
    const auto ragged = ragged_cells(simulation);
    for (const auto& strip : grid.strips) {
      const auto as = Vec3(strip.corners[0]), ae = Vec3(strip.corners[1]), bs = Vec3(strip.corners[2]), be = Vec3(strip.corners[3]);
      const auto normal = (be - as).Cross(bs - ae).NormalizedOr(Vec3::sAxisY());
      const float shade = .64f + .24f * std::abs(normal.Dot(Vec3(.4f, .68f, .28f)));
      // Переборка — лист толщиной `wall_thickness`: две грани; обшивка — поверхность модели.
      const auto sides = wall_sides(strip, normal);
      const auto quad = [&](const Vec3 a, const Vec3 b, const Vec3 c, const Vec3 d, const glm::vec4& color) {
        for (const auto side : sides) this->quad(a + side, b + side, c + side, d + side, color);
      };
      for (uint32_t r = 0; r < strip.rows; ++r) {
        const auto& row = grid.rows[strip.first_row + r];
        const float t0 = float(r) / float(strip.rows), t1 = float(r + 1) / float(strip.rows);
        const auto p0 = as + (bs - as) * t0, p1 = ae + (be - ae) * t0, q0 = as + (bs - as) * t1, q1 = ae + (be - ae) * t1;
        const float n = float(row.cells);
        const auto rough = [&](const uint32_t c) { return ragged.contains(row.first_cell + c); };
        uint32_t c = 0;
        while (c < row.cells) {
          const auto cell = tile(row.first_cell + c);
          const auto state = simulation.state(cell);
          const auto color = glm::vec4(tint(colors[size_t(state == plating::holed ? plating::intact : state)]) * shade, 0);
          if (rough(c)) {
            const auto k = grid.corners(cell);
            if (!hidden(k)) {
              const auto centre = (k[0] + k[1] + k[2] + k[3]) / 4;
              const auto outline = ragged_outline(cell, k, ragged.at(uint32_t(cell)));
              for (size_t i = 0; i < 8; i += 2) {
                quad(centre, outline[i], outline[i + 1], outline[(i + 2) % 8], color);
              }
            }
            ++c;
            continue;
          }
          uint32_t end = c + 1;
          while (end < row.cells && !rough(end) && simulation.state(tile(row.first_cell + end)) == state) ++end;
          if (state != plating::holed) {
            const std::array quad_points{p0 + (p1 - p0) * (float(c) / n), p0 + (p1 - p0) * (float(end) / n),
                                         q0 + (q1 - q0) * (float(end) / n), q0 + (q1 - q0) * (float(c) / n)};
            if (!hidden(quad_points))
              quad(quad_points[0], quad_points[1], quad_points[2], quad_points[3], color);
          }
          c = end;
        }
      }
    }
    draw_bulkhead_edges(simulation, ragged);
    // Кромка дыры: у пробоины от удара — загнутые лепестки обшивки (внутрь при давлении снаружи,
    // наружу при внутреннем взрыве), у реза резаком — ровная полоса.
    const auto metal = glm::vec4(tint(0x8b694d), 0);
    std::vector<tile> around;
    for (const auto& entry : simulation.leaks()) {
      if (entry.crack) continue;
      for (const auto cell : entry.cells) {
        const auto k = grid.corners(cell);
        // У переборки кромку дыры рисует торец листа (draw_bulkhead_edges), лепестков нет.
        if (hidden(k) || grid.strip(cell).outer != region::outside) continue;
        grid.neighbours(cell, around);
        const auto normal = grid.outward(cell);
        const auto centre = grid.centre(cell);
        const auto* blow = impact_at(simulation, centre);
        for (size_t side = 0; side < 4; ++side) {
          const auto p = k[side], q = k[(side + 1) % 4];
          if ((q - p).LengthSq() < 1e-8f) continue;
          const auto middle = (p + q) / 2;
          const bool torn = std::ranges::any_of(around, [&](const tile other) {
            return simulation.state(other) != plating::holed && on_boundary(middle, grid.corners(other));
          });
          if (!torn) continue;
          const auto inward = centre - middle;
          if (blow) {
            const float reach = .35f + .4f * noise(uint32_t(cell), uint32_t(8 + side));
            const float bend = (.35f + .4f * noise(uint32_t(cell), uint32_t(12 + side))) * (q - p).Length();
            const auto tip = middle + inward * reach * 2 + normal * (blow->outward ? bend : -bend);
            const float trim = .1f + .2f * noise(uint32_t(cell), uint32_t(16 + side));
            quad(p + (q - p) * trim, q + (p - q) * trim, tip, tip, metal);
            continue;
          }
          const auto strip_width = inward.NormalizedOr(Vec3::sZero()) * .025f;
          for (const float face : {-1.0f, 1.0f}) {
            const auto lift = normal * (face * .004f);
            quad(p + lift, q + lift, q + lift + strip_width, p + lift + strip_width, metal);
          }
        }
      }
    }
  }

  // Линии обшивки: края полос и каждый восьмой рельс (около метра, как шпангоуты), швы и трещины.
  void draw_plating_lines(const lab& simulation) {
    const auto& grid = layout.plating;
    for (const auto& strip : edges ? std::span(grid.strips) : std::span<const plate_strip>{}) {
      const auto as = Vec3(strip.corners[0]), ae = Vec3(strip.corners[1]), bs = Vec3(strip.corners[2]), be = Vec3(strip.corners[3]);
      const std::array outline{as, ae, be, bs};
      if (hidden(outline)) continue;
      // Линии чуть над гранью, чтобы проверка глубины их не прятала: у обшивки внутрь лодки,
      // у переборки — на обеих гранях.
      const auto outward = (be - as).Cross(bs - ae).NormalizedOr(Vec3::sAxisY());
      const bool hull = strip.outer == region::outside;
      const auto sides = hull ? std::array{-outward * .004f, -outward * .004f} : wall_sides(strip, outward);
      const size_t faces = hull ? 1 : 2;
      const auto segment = [&](const Vec3 a, const Vec3 b, const uint32_t rgb, const float opacity) {
        for (size_t f = 0; f < faces; ++f) {
          const auto lift = hull ? sides[f] : sides[f] * (1 + .004f / wall_thickness);
          this->segment(a + lift, b + lift, rgb, opacity);
        }
      };
      for (size_t i = 0; i < 4; ++i) {
        segment(outline[i], outline[(i + 1) % 4], 0x2b3f48, .55f);
      }
      // Мелкая сетка рядом с глазом: все ряды и столбцы, каждый восьмой рельс ярче (около метра,
      // как шпангоуты). Дальше 7 м — только восьмые, чтобы линии не сливались в пятно.
      const bool near = std::ranges::any_of(outline, [&](const Vec3 p) { return (p - eye).LengthSq() < 49; }) ||
                        ((as + ae + bs + be) / 4 - eye).LengthSq() < 49;
      for (uint32_t r = 1; r < strip.rows; ++r) {
        if (!near && r % 8 != 0) continue;
        const float t = float(r) / float(strip.rows);
        segment(as + (bs - as) * t, ae + (be - ae) * t, 0x2b3f48, r % 8 == 0 ? .35f : .16f);
      }
      if (!near) continue;
      for (uint32_t r = 0; r < strip.rows; ++r) {
        const auto& row = grid.rows[strip.first_row + r];
        const float t0 = float(r) / float(strip.rows), t1 = float(r + 1) / float(strip.rows);
        const auto p0 = as + (bs - as) * t0, p1 = ae + (be - ae) * t0, q0 = as + (bs - as) * t1, q1 = ae + (be - ae) * t1;
        for (uint32_t c = 1; c < row.cells; ++c) {
          const float u = float(c) / float(row.cells);
          segment(p0 + (p1 - p0) * u, q0 + (q1 - q0) * u, 0x2b3f48, .16f);
        }
      }
    }
    for (const auto& entry : simulation.leaks()) {
      if (!entry.crack) continue;
      for (const auto cell : entry.cells) {
        const auto k = grid.corners(cell);
        if (hidden(k)) continue;
        const auto a = (k[0] + k[3]) / 2, b = (k[1] + k[2]) / 2, m = grid.centre(cell) + (k[2] - k[1]) * .2f;
        for (const auto lift : cell_lifts(cell)) {
          segment(a + lift, m + lift, 0x15191b, .95f);
          segment(m + lift, b + lift, 0x15191b, .95f);
        }
      }
    }
    for (size_t i = 0; i < grid.size(); ++i) {
      if (simulation.state(tile(i)) != plating::welded) continue;
      const auto k = grid.corners(tile(i));
      if (hidden(k)) continue;
      for (const auto lift : cell_lifts(tile(i))) {
        for (size_t e = 0; e < 4; ++e) {
          segment(k[e] + lift, k[(e + 1) % 4] + lift, 0xc9c2a2, .8f);
        }
      }
    }
  }

  // Настил: лежащая или поднятая к борту секция — призма по контуру; сорванной нет.
  void draw_panels(const lab& simulation) {
    for (size_t i = 0; i < layout.panels.size(); ++i) {
      const auto state = simulation.panel(i);
      if (state == panel_state::torn) continue;
      const auto points = layout.panels[i].points(state == panel_state::raised);
      if (hidden(points) && state == panel_state::raised) continue;
      const size_t n = points.size() / 2;
      const auto rgb = state == panel_state::raised ? 0x6d7a7au : 0x5d6766u;
      const auto top = [&](const size_t k) { return points[2 * (k % n)]; };
      const auto bottom = [&](const size_t k) { return points[2 * (k % n) + 1]; };
      const auto normal = (top(1) - top(0)).Cross(top(2) - top(0)).NormalizedOr(Vec3::sAxisY());
      const float shade = .6f + .3f * std::abs(normal.Dot(Vec3(-.43f, .82f, .36f)));
      // Лист — решётка: шейдер вырезает просветы (метка 0,25), под настилом видно днище и воду.
      constexpr float grating = .25f;
      for (size_t k = 1; k + 1 < n; ++k) {
        quad(top(0), top(k), top(k + 1), top(k + 1), glm::vec4(tint(rgb) * shade, grating));
        quad(bottom(0), bottom(k + 1), bottom(k), bottom(k), glm::vec4(tint(rgb) * shade * .8f, grating));
      }
      for (size_t k = 0; k < n; ++k) {
        quad(top(k), bottom(k), bottom(k + 1), top(k + 1), glm::vec4(tint(rgb) * .55f, 0));
      }
    }
  }

  // Рамка секции настила (сами просветы решётки вырезает шейдер); у сорванной — только пустая рамка.
  void draw_panel_lines(const lab& simulation) {
    for (size_t i = 0; i < layout.panels.size(); ++i) {
      const auto& sheet = layout.panels[i];
      const auto state = simulation.panel(i);
      const auto points = sheet.points(state == panel_state::raised);
      if (hidden(points) && state == panel_state::raised) continue;
      const size_t n = points.size() / 2;
      const auto lift = state == panel_state::raised ? Vec3(-sheet.side * .004f, 0, 0) : Vec3(0, .004f, 0);
      std::vector<Vec3> top(n);
      for (size_t k = 0; k < n; ++k) {
        top[k] = points[2 * k] + (state == panel_state::torn ? Vec3::sZero() : lift);
      }
      for (size_t k = 0; k < n; ++k) {
        segment(top[k], top[(k + 1) % n], state == panel_state::torn ? 0xd08b52u : 0x2a3030u, .8f);
      }
    }
  }

  // Струя — конус своей длины: середина падает в воздухе, ширина растёт с расстоянием.
  void draw_jet(const jet& stream, const uint64_t tick) {
    const float reach = std::clamp(stream.length, .1f, 6.0f);
    auto side = stream.axis.Cross(Vec3::sAxisY());
    side = side.LengthSq() < 1e-4f ? Vec3::sAxisX() : side.Normalized();
    const auto depth = side.Cross(stream.axis).Normalized();
    const float seconds = float(tick % 6000) * tick_seconds;
    for (const float phase : {0.0f, .34f, .67f}) {
      const float u = std::fmod(seconds * 2.9f + phase, 1.0f);
      const float v = std::min(1.0f, u + .26f);
      const auto at = [&](const float t) { return stream.centre(reach * t); };
      const auto start = at(u), end = at(v);
      const float width = std::clamp(stream.width(reach * u), .02f, 1.2f);
      const auto a = side * width;
      const auto b = side * std::clamp(stream.width(reach * v), .02f, 1.2f);
      const auto color = glm::vec4(tint(0x77cadd), -.65f * (1 - .78f * u));
      quad(start - a, end - b, end + b, start + a, color);
      const auto thickness = depth * std::min(width * .4f, .085f);
      quad(start - thickness, end - thickness, end + thickness, start + thickness, color);
    }
  }

  void draw_aperture_water(const damage_aperture& aperture, const uint8_t stage) {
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
  }

  bool draw(renderer& render, const lab& simulation, const glm::mat4& view, const Vec3 direction, const uint32_t width,
            const uint32_t height, const std::optional<target> aimed) {
    vertices.clear();
    if (map) return draw_plan(render, simulation, width, height);
    if (cutaway && section) return draw_section(render, simulation, width, height);
    shell(false);
    for (const auto& fixture : simulation.fixtures()) {
      if (cutaway && (fixture.roof || (lower ? fixture.centre.GetY() > -.16f : fixture.centre.GetY() < -.16f ||
                                             fixture.centre.GetY() > layout.section_headroom + .12f))) continue;
      append(fixture, fixture.centre.GetY() <= 0);
    }
    for (size_t i = 0; i < layout.compartments.size(); ++i) {
      const auto& room = layout.compartments[i];
      if (room.mesh) continue;
      if (room.floor >= 0 && std::ranges::any_of(layout.ladders, [&](const ladder_zone& rungs) {
            return rungs.area.min.GetX() < room.x_max && rungs.area.max.GetX() > room.x_min &&
                   rungs.area.min.GetZ() < room.z_max && rungs.area.max.GetZ() > room.z_min; })) continue;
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
      // Манометр: циферблат сбоку от проёма, цвет — перепад давления на пороге.
      if (door.normal != axis::y) {
        const float difference = std::abs(simulation.door_difference(passage(i)));
        const auto dial = difference < 5e3f ? 0x7fc98bu : difference < 1e5f ? 0xe0b45au : 0xe0584au;
        auto along = Vec3::sZero();
        along.SetComponent(door.normal == axis::x ? 2 : 0, door.width / 2 + .16f);
        append({door.centre + along + Vec3(0, 1.45f, 0), {.07f, .07f, .07f}, dial});
      }
    }

    if (!cutaway || !lower) {
      for (size_t i = 0; i < layout.patches.size(); ++i) {
        if (const auto& aperture = layout.patches[i].aperture) {
          draw_aperture_solid(*aperture, simulation.damage(patch(i)));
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
    draw_plating(simulation);
    if (cutaway) plating_cut(simulation, 1, lower ? layout.lower_floor : .02f, 0x6f95a3);
    draw_appendages();
    draw_casing(simulation);
    draw_panels(simulation);
    if (const auto loose = simulation.item(); loose && (!cutaway || lower == (loose->centre.GetY() < -.12f))) append(*loose);
    const auto crate = simulation.cargo();
    if (!cutaway || lower == (crate.centre.GetY() < -.12f)) append(crate);
    if (cutaway && lower == (simulation.feet().GetY() < -.12f)) {
      if (const auto limbs = simulation.doll(); !limbs.empty()) {
        for (const auto& limb : limbs) {
          append(limb);
        }
      } else if (simulation.swimming()) {
        append({simulation.feet() + Vec3(0, .495f, 0), {.2f, .2f, .8f}, 0xe7ad66, simulation.body_rotation()});
      } else {
        const float height = simulation.crouched() ? .77f : 1.52f;
        append({simulation.feet() + Vec3(0, height / 2, 0), {.22f, height / 2, .22f}, 0xe7ad66});
      }
    }
    const auto solids = uint32_t(vertices.size());

    const glm::vec4 water(tint(0x3daabf), -.40f);
    for (size_t i = 0; i < layout.compartments.size(); ++i) {
      const auto& room = layout.compartments[i];
      const float depth = simulation.level(region(i));
      if (depth <= .01f || (cutaway && lower != (room.floor < 0))) continue;
      const float y = room.floor + depth;
      if (room.mesh) {
        for (const auto& part : room.mesh->section(y)) {
          polygon(part, y, water);
        }
        continue;
      }
      const float beam = room.in_hull ? std::min(layout.beam_at(room.z_min, y), layout.beam_at(room.z_max, y)) : 20.0f;
      const float left = std::max(-beam, room.x_min);
      const float right = std::min(beam, room.x_max);
      if (left < right) rectangle(left, right, room.z_min, room.z_max, y, water);
    }
    if (!cutaway || !lower) {
      const auto pool = [&](const bounds& area) {
        rectangle(area.min.GetX(), area.max.GetX(), area.min.GetZ(), area.max.GetZ(), layout.surface(), water);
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
          draw_aperture_water(*aperture, simulation.damage(patch(i)));
      }
      for (const auto& stream : simulation.jets()) {
        draw_jet(stream, simulation.tick());
      }
    }
    const auto waters = uint32_t(vertices.size());

    draw_plating_lines(simulation);
    if (edges) draw_panel_lines(simulation);
    if (cutaway) shell_cut(1, lower ? layout.lower_floor : .02f, 0x6f95a3);
    const auto lines = uint32_t(vertices.size());
    if (cutaway && skin) hull_outline();
    if (!cutaway) {
      const auto p = eye + direction * .15f;
      const auto right = direction.Cross(Vec3::sAxisY()).Normalized();
      const auto up = right.Cross(direction);
      const auto rgb = aimed ? 0xf6cb7b : 0xc9d7d5;
      segment(p - .0025f * right, p + .0025f * right, rgb, .9f);
      segment(p - .0025f * up, p + .0025f * up, rgb, .9f);
    }
    return render.draw(view, width, height, vertices, solids, waters, lines);
  }
};

std::string status(const lab& simulation, const scene& visual, const boat_layout& layout,
                   const std::optional<target> selected,
                   const std::string_view response, const std::string_view weapon) {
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
    std::vector<std::array<size_t, 2>> damaged(layout.compartments.size());
    for (const auto& entry : simulation.leaks()) {
      damaged[size_t(entry.inner)][entry.crack ? 0 : 1] += entry.cells.size();
    }
    for (size_t room = 0; room < layout.compartments.size(); ++room) {
      const auto [cracked, holed] = damaged[room];
      if (cracked + holed == 0 || std::ranges::none_of(deck.rooms, [&](const floor_outline& part) { return size_t(part.room) == room; }))
        continue;
      if (!repairs.empty()) repairs += ", ";
      repairs += std::format("{} plating: {} holed, {} cracked", layout.compartments[room].name, holed, cracked);
    }
    return std::format("{} | {} | {} | M next deck / P walk", layout.name, deck.name,
                       repairs.empty() ? "No repairs on this deck" : repairs);
  }
  const auto name = selected ? layout.name_of(*selected) : std::string_view("-");
  const auto stance = simulation.swimming() ? "SWIM" : simulation.crouched() ? "CROUCH" : "STAND";
  const auto view = visual.cutaway ? (visual.section ? "CROSS-SECTION: looking +Z" : visual.lower ? "LOWER DECK" : "MAIN DECK") :
    visual.remote ? "OPTICS" : simulation.on_ladder() ? "LADDER" : stance;
  const auto trace = [&]() {
    if (!selected) return std::string();
    if (selected->kind == target_kind::hull)
      return std::format(" {}/{}", simulation.damage(patch(selected->index)), last_damage_stage);
    if (selected->kind == target_kind::tile) {
      constexpr std::array names{"intact", "welded", "cracked", "holed"};
      return std::format(" {} {:.3f} m³/s", names[size_t(simulation.state(tile(selected->index)))],
                         simulation.inflow(tile(selected->index)));
    }
    if (selected->kind == target_kind::door)
      return std::format("{} Δp {:.2f} bar", simulation.opened(passage(selected->index)) ? " open" : " closed",
                         simulation.door_difference(passage(selected->index)) / 1e5f);
    if (selected->kind == target_kind::panel) {
      constexpr std::array names{" laid", " raised", " torn"};
      return std::string(names[size_t(simulation.panel(selected->index))]);
    }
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
  const auto depth = layout.depth > 0 ? std::format(" | DEPTH {:.0f} m", layout.depth) : std::string();
  const auto worn = simulation.suit() ? std::string_view(layout.suits[*simulation.suit()].name) : std::string_view("no suit");
  const auto knocked = simulation.ragdoll() ? std::format(" RAGDOLL {:.0f} N", simulation.jet_force()) :
    simulation.knocked_down() ? std::string(" GETTING UP") :
    simulation.jet_force() > 0 ? std::format(" jet {:.0f} N", simulation.jet_force()) : std::string();
  const auto body = std::format("{} {:.1f}/{:.0f} bar{}{} | J {} (N)", worn, simulation.ambient() / 1e5f, simulation.pressure_limit() / 1e5f,
                                simulation.incapacitated() ? " DOWN (R)" : "", knocked, weapon);
  return std::format("{}{} | {} | {} | {}{} {} | water {:.2f} m | {} {:.2f} m | {} | DOCK {} | OPT {}",
    layout.name, depth, view, layout.region_name(where), name, trace(), response, simulation.level(where),
    wettest, peak, body, simulation.docked() ? "LATCH" : "FREE", simulation.optic_ready() ? "ON" : "OFF");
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
  visual.vertices.reserve(131'072);
  playground::free_camera camera;
  camera.yaw = pi / 2;
  float optic_goal = 0;
  keys buttons;
  auto [last_x, last_y] = input::cursor_pos(window.get());
  auto last_time = std::chrono::steady_clock::now();
  playground::frame_pacer pacer(60);
  std::string_view response;
  uint64_t response_until = 0;
  uint64_t torch_ready = 0;
  // Чем бьёт `J`: профили из TAVL по кругу, последним — круг-проба 0,2 м. Seed — номер удара.
  size_t weapon = 0;
  uint32_t strikes = 0;
  uint32_t frames = 0;
  double elapsed = 0;
  bool flashlight = false;
  bool fall_pending = options.fall;
  bool jump_pending = false;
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
      torch_ready = 0;
      strikes = 0;
      fall_pending = false;
      jump_pending = false;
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
    if (buttons.edge("edges")) visual.edges = !visual.edges;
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
    // Пловец плывёт туда, куда смотрит: взгляд вниз — вниз.
    const auto ahead = simulation->swimming() ? jp(camera.forward()) : forward;
    controls control;
    control.crouch = simulation->crouched();
    if (!visual.remote && !visual.cutaway && !visual.map) {
      control.motion = ahead * axis("forward", "back") + right * axis("right", "left") +
                       Vec3(0, axis("rise", "sink"), 0);
      control.crouch = input::events::is_pressed("crouch");
      // Нажатие держится до ближайшего шага симуляции: кадр может пройти и без шага.
      fall_pending = fall_pending || buttons.edge("fall");
      // Пробел на полу — прыжок; на лестнице и в воде он же подъём.
      jump_pending = jump_pending || buttons.edge("rise");
    }
    elapsed += dt;
    constexpr double fixed_seconds = 1.0 / 60;
    while (elapsed >= fixed_seconds) {
      control.fall = std::exchange(fall_pending, false);
      control.jump = std::exchange(jump_pending, false);
      simulation->step(control);
      elapsed -= fixed_seconds;
    }
    if (!simulation->optic_ready()) visual.remote = false;

    const auto aim_direction = jp(camera.forward());
    std::optional<target> selected, tool;
    if (!visual.cutaway && !visual.remote && !visual.map) {
      selected = simulation->aim(simulation->eye(), aim_direction);
      tool = simulation->aim(simulation->eye(), aim_direction, true);
    }
    {
      // Руками — `E`; инструментом (`J`, `K`, `X`) — сквозь настил. Сварка и резак работают,
      // пока клавиша зажата: ячейка за 0,1 с.
      const auto operate = [&](const std::string_view key, const action operation) {
        const auto& item = operation == action::use ? selected : tool;
        if (!item) return;
        const bool torch = operation == action::repair || operation == action::cut;
        const bool held = torch && item->kind == target_kind::tile && input::events::is_pressed(key) &&
                          simulation->tick() >= torch_ready;
        if (!buttons.edge(key) && !held) return;
        // Сбитый с ног и выведенный из строя ничего не делает, в том числе не бьёт `J`.
        if (simulation->knocked_down() || simulation->incapacitated()) return;
        if (torch) torch_ready = simulation->tick() + 6;
        const auto selected = item;
        bool done = false;
        if (selected->kind == target_kind::tile && operation == action::damage) {
          // Удар по обшивке в точке прицела: узор выбранного профиля (ход — направление взгляда)
          // или круг-проба 0,2 м с трещинами вокруг.
          const auto cell = tile(selected->index);
          const auto normal = layout.plating.outward(cell);
          const float facing = aim_direction.Dot(normal);
          auto at = layout.plating.centre(cell);
          if (std::abs(facing) > 1e-4f)
            at = simulation->eye() + aim_direction * ((at - simulation->eye()).Dot(normal) / facing);
          if (weapon < layout.profiles.size()) simulation->strike(at, weapon, ++strikes, aim_direction);
          else simulation->strike(at, .2f);
          done = true;
        } else {
          done = simulation->operated(*selected, operation);
        }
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
      operate("cut", action::cut);
    }

    if (buttons.edge("impact")) weapon = (weapon + 1) % (layout.profiles.size() + 1);
    // Костюм по кругу: без костюма → объявленные в TAVL.
    if (buttons.edge("suit") && !layout.suits.empty()) {
      const auto worn = simulation->suit();
      simulation->wear(!worn ? std::optional<size_t>(0) : *worn + 1 < layout.suits.size() ? std::optional(*worn + 1) : std::nullopt);
    }
    if (buttons.edge("toss") && simulation->item() && !visual.cutaway && !visual.remote && !visual.map &&
        !simulation->knocked_down() && !simulation->incapacitated())
      simulation->toss(simulation->eye() + aim_direction * .45f, aim_direction * 4.0f);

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
    const auto shown = tool && tool->kind == target_kind::tile ? tool : selected;
    const auto title = status(*simulation, visual, layout, shown, simulation->tick() < response_until ? response : "",
                              weapon < layout.profiles.size() ? std::string_view(layout.profiles[weapon].name) : "probe 0.2 m");
    if (title != input::window_title(window.get())) input::set_window_title(window.get(), title);
    const auto [width, height] = input::framebuffer_size(window.get());
    if (visual.draw(render, *simulation, view, direction, width, height, shown)) ++frames;
    if (options.frames && options.frames == frames) break;
    pacer.wait();
  }
  std::cout << "PHY05: " << frames << " frames, " << simulation->tick() << " ticks\n";
}

}
