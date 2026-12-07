#include "model_import.h"

#include <cgltf.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <map>
#include <numbers>

#include "devils_engine/utils/error.h"

namespace devils_engine::phy05 {
namespace {

using utils::error;
constexpr float epsilon = .0001f;
constexpr float degenerate_ratio = 1e-5f;
// Корпус, объёмы и палубы — игровая геометрия: тысячи колец сетки обшивки на плотном меше дороги.
constexpr size_t max_node_triangles = 8192;
constexpr float max_coordinate = 256;
constexpr size_t water_samples = 65;

Vec3 transform(const std::array<float, 16>& matrix, const Vec3 p) {
  return Vec3(matrix[0], matrix[1], matrix[2]) * p.GetX() + Vec3(matrix[4], matrix[5], matrix[6]) * p.GetY() +
         Vec3(matrix[8], matrix[9], matrix[10]) * p.GetZ() + Vec3(matrix[12], matrix[13], matrix[14]);
}

auto xyz(const Vec3 point) { return std::array{point.GetX(), point.GetY(), point.GetZ()}; }

std::string point_text(const Vec3 p) { return std::format("({:.3f}, {:.3f}, {:.3f})", p.GetX(), p.GetY(), p.GetZ()); }

float turn(const Vec3 a, const Vec3 b, const Vec3 p) {
  return (b.GetX() - a.GetX()) * (p.GetZ() - a.GetZ()) - (b.GetZ() - a.GetZ()) * (p.GetX() - a.GetX());
}

std::vector<Vec3> convex_outline(std::vector<Vec3> points) {
  for (auto& point : points) {
    point.SetY(0);
  }
  std::ranges::sort(points, std::less<>{}, xyz);
  points.erase(std::unique(points.begin(), points.end()), points.end());
  if (points.size() < 3) return {};

  std::vector<Vec3> boundary;
  const auto append = [&](const Vec3 point, const size_t base) {
    while (boundary.size() >= base + 2 && turn(boundary[boundary.size() - 2], boundary.back(), point) <= epsilon) {
      boundary.pop_back();
    }
    boundary.push_back(point);
  };
  for (const auto point : points) {
    append(point, 0);
  }
  const size_t upper = boundary.size() - 1;
  for (size_t i = points.size() - 1; i > 0; --i) {
    append(points[i - 1], upper);
  }
  boundary.pop_back();
  return boundary.size() >= 3 ? boundary : std::vector<Vec3>{};
}

float area(const std::span<const Vec3> points) {
  float sum = 0;
  for (size_t i = 2; i < points.size(); ++i) {
    sum += turn(points[0], points[i - 1], points[i]);
  }
  return std::abs(sum) / 2;
}

}

struct glb_model::document {
  std::unique_ptr<cgltf_data, decltype(&cgltf_free)> scene{nullptr, cgltf_free};
  std::string path;

  const cgltf_node& find(const std::string_view name) const {
    const cgltf_node* result = nullptr;
    for (size_t i = 0; i < scene->nodes_count; ++i) {
      const auto& node = scene->nodes[i];
      if (!node.name || name != node.name) continue;
      if (result) error{}("{}: GLB node '{}' is ambiguous", path, name);
      result = &node;
    }
    if (!result) error{}("{}: GLB node '{}' is missing", path, name);
    return *result;
  }
};

glb_model::glb_model(const std::filesystem::path& path) : data(std::make_unique<document>()) {
  data->path = path.generic_string();
  std::error_code ec;
  const auto size = std::filesystem::file_size(path, ec);
  if (ec || size > 64 * 1024 * 1024) error{}("{}: GLB file is unavailable or exceeds 64 MiB", data->path);
  const cgltf_options options{};
  cgltf_data* parsed = nullptr;
  auto status = cgltf_parse_file(&options, data->path.c_str(), &parsed);
  if (status != cgltf_result_success) error{}("{}: could not parse GLB, cgltf status {}", data->path, int(status));
  data->scene.reset(parsed);
  if (parsed->file_type != cgltf_file_type_glb || parsed->buffers_count != 1 || parsed->buffers[0].uri)
    error{}("{}: PHY05 expects one embedded GLB buffer", data->path);
  status = cgltf_load_buffers(&options, parsed, data->path.c_str());
  if (status == cgltf_result_success) status = cgltf_validate(parsed);
  if (status != cgltf_result_success) error{}("{}: invalid GLB buffer, cgltf status {}", data->path, int(status));
}

glb_model::~glb_model() = default;

Vec3 glb_model::origin(const std::string_view name) const {
  std::array<float, 16> matrix;
  cgltf_node_transform_world(&data->find(name), matrix.data());
  const Vec3 point(matrix[12], matrix[13], matrix[14]);
  if (!std::ranges::all_of(xyz(point), [](const float x) { return std::isfinite(x) && std::abs(x) < 256; }))
    error{}("{}: GLB node '{}' has an invalid origin", data->path, name);
  return point;
}

std::vector<triangle> glb_model::mesh(const std::string_view name) const {
  const auto& node = data->find(name);
  if (!node.mesh) error{}("{}: GLB node '{}' has no mesh", data->path, name);
  std::array<float, 16> matrix;
  cgltf_node_transform_world(&node, matrix.data());
  const bool mirrored = Vec3(matrix[0], matrix[1], matrix[2]).Cross(Vec3(matrix[4], matrix[5], matrix[6]))
                          .Dot(Vec3(matrix[8], matrix[9], matrix[10])) < 0;
  std::vector<triangle> faces;
  for (size_t i = 0; i < node.mesh->primitives_count; ++i) {
    const auto& primitive = node.mesh->primitives[i];
    const auto* positions = cgltf_find_accessor(&primitive, cgltf_attribute_type_position, 0);
    if (primitive.type != cgltf_primitive_type_triangles || !positions || positions->is_sparse ||
        primitive.has_draco_mesh_compression || (primitive.indices && primitive.indices->is_sparse))
      error{}("{}: GLB node '{}' needs ordinary triangle positions and indices", data->path, name);
    const size_t count = primitive.indices ? primitive.indices->count : positions->count;
    if (count % 3)
      error{}("{}: GLB node '{}' primitive {} has {} indices, not a whole number of triangles", data->path, name, i, count);
    if (faces.size() + count / 3 > max_node_triangles)
      error{}("{}: GLB node '{}' has more than {} triangles; hull, volumes and decks are low-poly game geometry, "
              "keep the detailed look in separate visual nodes", data->path, name, max_node_triangles);
    for (size_t index = 0; index < count; index += 3) {
      triangle face;
      for (size_t k = 0; k < face.size(); ++k) {
        const auto vertex = primitive.indices ? cgltf_accessor_read_index(primitive.indices, index + k) : index + k;
        std::array<float, 3> p;
        if (vertex >= positions->count || !cgltf_accessor_read_float(positions, vertex, p.data(), p.size()))
          error{}("{}: GLB node '{}' has an invalid position index {}", data->path, name, vertex);
        face[k] = transform(matrix, Vec3(p[0], p[1], p[2]));
        if (!std::ranges::all_of(xyz(face[k]), [](const float x) { return std::isfinite(x) && std::abs(x) < max_coordinate; }))
          error{}("{}: GLB node '{}' vertex {} at {} is not finite or lies more than {} m from the origin", data->path,
                  name, vertex, point_text(face[k]), max_coordinate);
      }
      // Вырожденный — высота треугольника меньше 1e-5 его длинного ребра: такой треугольник не
      // задаёт плоскости, а мелкие треугольники нормальной формы допустимы.
      const float longest = std::max({(face[1] - face[0]).Length(), (face[2] - face[1]).Length(), (face[0] - face[2]).Length()});
      const float height = (face[1] - face[0]).Cross(face[2] - face[0]).Length() / std::max(longest, 1e-12f);
      if (height <= degenerate_ratio * longest)
        error{}("{}: GLB node '{}' triangle {} at {} is degenerate: height {:.2e} m on a {:.4f} m edge, needs at least {:.0e} of the edge",
                data->path, name, faces.size(), point_text((face[0] + face[1] + face[2]) / 3), height, longest, degenerate_ratio);
      if (mirrored) std::swap(face[1], face[2]);
      faces.push_back(face);
    }
  }
  if (faces.empty()) error{}("{}: GLB node '{}' has no triangles", data->path, name);
  return faces;
}

bounds extent_of(const std::span<const triangle> faces) {
  bounds result{faces.front()[0], faces.front()[0]};
  for (const auto& face : faces) {
    for (const auto point : face) {
      result.min = Vec3::sMin(result.min, point);
      result.max = Vec3::sMax(result.max, point);
    }
  }
  return result;
}

volume_mesh closed_volume(std::vector<triangle> faces, const std::string_view source, const std::string_view node) {
  // Части — связные по общим рёбрам группы треугольников.
  using point_key = std::array<float, 3>;
  std::map<std::pair<point_key, point_key>, std::vector<size_t>> by_edge;
  for (size_t i = 0; i < faces.size(); ++i) {
    const auto& [a, b, c] = faces[i];
    for (const auto& [first, second] : {std::pair{a, b}, std::pair{b, c}, std::pair{c, a}}) {
      by_edge[std::minmax(xyz(first), xyz(second))].push_back(i);
    }
  }
  std::vector<size_t> parent(faces.size());
  for (size_t i = 0; i < parent.size(); ++i) parent[i] = i;
  const auto root = [&](size_t i) {
    while (parent[i] != i) i = parent[i] = parent[parent[i]];
    return i;
  };
  for (const auto& [key, users] : by_edge) {
    if (users.size() == 2) {
      parent[root(users[1])] = root(users[0]);
      continue;
    }
    // У ребра, по которому касаются две выпуклые части, четыре грани. Грань продолжается соседкой,
    // ближайшей по углу вокруг ребра со стороны её внутренности: так пары не пересекают чужую часть.
    // Совпавшие общие грани двух частей лежат под одним углом, их разводит ориентация.
    const Vec3 a(key.first[0], key.first[1], key.first[2]), b(key.second[0], key.second[1], key.second[2]);
    const auto axis = (b - a).NormalizedOr(Vec3::sZero());
    const auto across = axis.GetNormalizedPerpendicular();
    const auto turn = axis.Cross(across);
    std::vector<float> angle(users.size());
    std::vector<int> inward(users.size());
    for (size_t k = 0; k < users.size(); ++k) {
      const auto& face = faces[users[k]];
      auto third = face[0];
      for (const auto p : face) {
        if (xyz(p) != key.first && xyz(p) != key.second) third = p;
      }
      const auto off = third - a - axis * axis.Dot(third - a);
      angle[k] = std::atan2(turn.Dot(off), across.Dot(off));
      const auto normal = (face[1] - face[0]).Cross(face[2] - face[0]);
      inward[k] = axis.Cross(off).Dot(-normal) > 0 ? 1 : -1;
    }
    for (size_t k = 0; k < users.size(); ++k) {
      size_t best = k;
      float nearest = 7;
      for (size_t m = 0; m < users.size(); ++m) {
        // Пара замыкает клин: внутренность второй грани смотрит обратно на первую.
        if (m == k || inward[m] == inward[k]) continue;
        float delta = (angle[m] - angle[k]) * float(inward[k]);
        if (delta <= 1e-4f) delta += 2 * std::numbers::pi_v<float>;  // общая грань двух частей лежит под тем же углом
        if (delta < nearest) nearest = delta, best = m;
      }
      parent[root(users[best])] = root(users[k]);
    }
  }
  std::map<size_t, std::vector<triangle>> groups;
  for (size_t i = 0; i < faces.size(); ++i) groups[root(i)].push_back(faces[i]);

  volume_mesh result{extent_of(faces), {}, {}, std::vector<float>(water_samples), 0};
  for (auto& [key, part_faces] : groups) {
    const size_t index = result.parts.size();
    const auto part_extents = extent_of(part_faces);
    const auto where = (part_extents.min + part_extents.max) / 2;
    struct edge_use { int count = 0; int direction = 0; };
    std::map<std::pair<point_key, point_key>, edge_use> edges;
    double signed_volume = 0;
    for (const auto& [a, b, c] : part_faces) {
      signed_volume += (a - where).Dot((b - where).Cross(c - where)) / 6.0;
      for (const auto& [first, second] : {std::pair{a, b}, std::pair{b, c}, std::pair{c, a}}) {
        const auto x = xyz(first), y = xyz(second);
        auto& edge = edges[std::minmax(x, y)];
        ++edge.count;
        edge.direction += x < y ? 1 : -1;
      }
    }
    for (const auto& [ends, use] : edges) {
      const auto middle = (Vec3(ends.first[0], ends.first[1], ends.first[2]) + Vec3(ends.second[0], ends.second[1], ends.second[2])) / 2;
      if (use.count != 2)
        error{}("{}: GLB volume '{}' part {} around {} is not closed: the edge at {} has {} faces instead of 2{}",
                source, node, index, point_text(where), point_text(middle), use.count,
                use.count > 2 ? "; convex parts of one volume may touch along edges and faces but must not overlap" : "");
      if (use.direction != 0)
        error{}("{}: GLB volume '{}' part {} around {} has inconsistent face orientation at the edge {}",
                source, node, index, point_text(where), point_text(middle));
    }
    if (std::abs(signed_volume) < .001)
      error{}("{}: GLB volume '{}' part {} around {} encloses {:.4f} m³, needs at least 0.001", source, node, index,
              point_text(where), std::abs(signed_volume));
    if (signed_volume < 0) {
      for (auto& face : part_faces) std::swap(face[1], face[2]);
    }
    volume_part part{part_extents, std::move(part_faces), {}};
    for (const auto& face : part.faces) {
      const auto normal = (face[1] - face[0]).Cross(face[2] - face[0]).Normalized();
      const float offset = normal.Dot(face[0]);
      if (std::ranges::none_of(part.planes, [&](const auto& plane) {
            return plane.first.Dot(normal) > 1 - 1e-5f && std::abs(plane.second - offset) < epsilon; }))
        part.planes.push_back({normal, offset});
    }
    // Выпуклость: ни одна вершина части не лежит снаружи плоскости её грани.
    for (const auto& [normal, offset] : part.planes) {
      for (const auto& face : part.faces) {
        for (const auto vertex : face) {
          const float outside = normal.Dot(vertex) - offset;
          if (outside > epsilon)
            error{}("{}: GLB volume '{}' part {} around {} is not convex: vertex {} lies {:.4f} m outside its face plane "
                    "with normal {}; split the volume into convex parts", source, node, index, point_text(where),
                    point_text(vertex), outside, point_text(normal));
        }
      }
    }
    result.capacity += float(std::abs(signed_volume));
    result.faces.insert(result.faces.end(), part.faces.begin(), part.faces.end());
    result.parts.push_back(std::move(part));
  }
  // Части касаются гранями, но не перекрываются: вершина или центр одной не лежит строго внутри другой.
  const auto strictly_inside = [](const volume_part& part, const Vec3 point) {
    return std::ranges::all_of(part.planes, [&](const auto& plane) { return plane.first.Dot(point) - plane.second < -.002f; });
  };
  for (size_t i = 0; i < result.parts.size(); ++i) {
    for (size_t j = 0; j < result.parts.size(); ++j) {
      if (i == j) continue;
      const auto& a = result.parts[i];
      std::vector<Vec3> probes{(a.extents.min + a.extents.max) / 2};
      for (const auto& face : a.faces) {
        probes.insert(probes.end(), face.begin(), face.end());
        probes.push_back((face[0] + face[1] + face[2]) / 3);
      }
      for (const auto probe : probes) {
        if (a.contains(probe) && strictly_inside(result.parts[j], probe))
          error{}("{}: GLB volume '{}' parts {} and {} overlap at {}", source, node, i, j, point_text(probe));
      }
    }
  }
  const auto& extents = result.extents;
  const float step = (extents.max.GetY() - extents.min.GetY()) / (water_samples - 1);
  const auto area_at = [&](const float y) {
    float sum = 0;
    for (const auto& outline : result.section(y)) sum += area(outline);
    return sum;
  };
  float previous_area = area_at(extents.min.GetY());
  for (size_t i = 1; i < water_samples; ++i) {
    const float y = extents.min.GetY() + step * float(i);
    const float next_area = area_at(y);
    const float midpoint_area = area_at(y - step / 2);
    result.water_volume[i] = result.water_volume[i - 1] + step * (previous_area + 4 * midpoint_area + next_area) / 6;
    previous_area = next_area;
  }
  const float scale = result.capacity / result.water_volume.back();
  for (auto& v : result.water_volume) {
    v *= scale;
  }
  result.water_volume.back() = result.capacity;
  return result;
}

bool volume_part::contains(const Vec3 point) const {
  if ((point - extents.min).ReduceMin() < -epsilon || (extents.max - point).ReduceMin() < -epsilon) return false;
  return std::ranges::none_of(planes, [&](const auto& plane) { return plane.first.Dot(point) - plane.second > epsilon; });
}

std::vector<Vec3> volume_part::section(const float y) const {
  if (y < extents.min.GetY() - epsilon || y > extents.max.GetY() + epsilon) return {};
  std::vector<Vec3> points;
  for (const auto& face : faces) {
    for (size_t i = 0; i < face.size(); ++i) {
      const auto a = face[i], b = face[(i + 1) % face.size()];
      const float ya = a.GetY() - y, yb = b.GetY() - y;
      if (std::abs(ya) <= epsilon) points.push_back(a);
      if ((ya < -epsilon && yb > epsilon) || (ya > epsilon && yb < -epsilon))
        points.push_back(a + (b - a) * (ya / (ya - yb)));
    }
  }
  return convex_outline(std::move(points));
}

bool volume_mesh::contains(const Vec3 point) const {
  return std::ranges::any_of(parts, [&](const volume_part& part) { return part.contains(point); });
}

std::vector<std::vector<Vec3>> volume_mesh::section(const float y) const {
  std::vector<std::vector<Vec3>> result;
  for (const auto& part : parts) {
    auto outline = part.section(y);
    if (!outline.empty()) result.push_back(std::move(outline));
  }
  return result;
}

float volume_mesh::depth_at(const float volume) const {
  const auto hi = std::ranges::lower_bound(water_volume, volume);
  if (hi == water_volume.begin()) return 0;
  if (hi == water_volume.end()) return extents.max.GetY() - extents.min.GetY();
  const auto i = float(hi - water_volume.begin() - 1);
  const float t = (volume - *(hi - 1)) / (*hi - *(hi - 1));
  return (i + t) * (extents.max.GetY() - extents.min.GetY()) / float(water_volume.size() - 1);
}

float volume_mesh::volume_at(const float depth) const {
  const auto index = std::clamp(depth / (extents.max.GetY() - extents.min.GetY()), 0.0f, 1.0f)
    * float(water_volume.size() - 1);
  const auto a = size_t(index);
  const auto b = std::min(a + 1, water_volume.size() - 1);
  return std::lerp(water_volume[a], water_volume[b], index - float(a));
}

std::vector<Vec3> footprint(const std::span<const triangle> faces, const std::string_view node) {
  const auto extent = extent_of(faces);
  if (extent.max.GetY() - extent.min.GetY() > epsilon)
    error{}("PHY05: GLB deck '{}' must be planar", node);
  std::vector<Vec3> points;
  float triangles_area = 0;
  for (const auto& face : faces) {
    points.insert(points.end(), face.begin(), face.end());
    triangles_area += area(face);
  }
  auto outline = convex_outline(std::move(points));
  if (outline.empty() || std::abs(area(outline) - triangles_area) > .002f)
    error{}("PHY05: GLB deck '{}' must have one convex footprint", node);
  return outline;
}

std::vector<Vec3> intersect_footprints(std::vector<Vec3> subject, const std::span<const Vec3> clip) {
  for (size_t i = 0; i < clip.size() && !subject.empty(); ++i) {
    std::vector<Vec3> next;
    const auto edge_a = clip[i], edge_b = clip[(i + 1) % clip.size()];
    for (size_t j = 0; j < subject.size(); ++j) {
      const auto a = subject[j], b = subject[(j + 1) % subject.size()];
      const float da = turn(edge_a, edge_b, a), db = turn(edge_a, edge_b, b);
      if (da >= 0) next.push_back(a);
      if ((da < 0) != (db < 0)) next.push_back(a + (b - a) * (da / (da - db)));
    }
    subject = std::move(next);
  }
  if (area(subject) < .001f) return {};
  return convex_outline(std::move(subject));
}

}

namespace devils_engine::phy05 {
namespace {

constexpr float plane_tolerance = .002f;

Vec3 snap(const Vec3 p) {
  const auto mm = [](const float x) { return float(std::llround(double(x) * 1000)) / 1000; };
  return {mm(p.GetX()), mm(p.GetY()), mm(p.GetZ())};
}

struct plane_basis {
  Vec3 origin, u, v, n;

  explicit plane_basis(const Vec3 point, const Vec3 normal) : origin(point), n(normal) {
    u = std::abs(n.GetY()) < .9f ? Vec3::sAxisY().Cross(n).Normalized() : Vec3::sAxisX().Cross(n).Normalized();
    v = n.Cross(u);
  }
  std::array<float, 2> to(const Vec3 p) const { return {(p - origin).Dot(u), (p - origin).Dot(v)}; }
  Vec3 from(const std::array<float, 2> p) const { return origin + u * p[0] + v * p[1]; }
};

using flat = std::array<float, 2>;

float cross2(const flat a, const flat b, const flat p) {
  return (b[0] - a[0]) * (p[1] - a[1]) - (b[1] - a[1]) * (p[0] - a[0]);
}

std::vector<flat> hull2(std::vector<flat> points) {
  std::ranges::sort(points);
  points.erase(std::unique(points.begin(), points.end(), [](const flat a, const flat b) {
    return std::abs(a[0] - b[0]) < 1e-5f && std::abs(a[1] - b[1]) < 1e-5f;
  }), points.end());
  if (points.size() < 3) return {};
  std::vector<flat> boundary;
  const auto append = [&](const flat point, const size_t base) {
    while (boundary.size() >= base + 2 && cross2(boundary[boundary.size() - 2], boundary.back(), point) <= 1e-6f) {
      boundary.pop_back();
    }
    boundary.push_back(point);
  };
  for (const auto point : points) {
    append(point, 0);
  }
  const size_t upper = boundary.size() - 1;
  for (size_t i = points.size() - 1; i > 0; --i) {
    append(points[i - 1], upper);
  }
  boundary.pop_back();
  return boundary;
}

}

std::vector<planar_face> planar_faces(const std::span<const triangle> faces, const bool snapped) {
  struct group { Vec3 normal; float offset; std::vector<Vec3> points; float covered = 0; };
  std::vector<group> groups;
  for (const auto& face : faces) {
    const auto normal = (face[1] - face[0]).Cross(face[2] - face[0]).Normalized();
    const float offset = normal.Dot(face[0]);
    auto found = std::ranges::find_if(groups, [&](const group& g) {
      return g.normal.Dot(normal) > 1 - 1e-5f && std::abs(g.offset - offset) < plane_tolerance;
    });
    if (found == groups.end()) found = groups.insert(groups.end(), group{normal, offset, {}});
    found->points.insert(found->points.end(), face.begin(), face.end());
    found->covered += (face[1] - face[0]).Cross(face[2] - face[0]).Length() / 2;
  }
  std::vector<planar_face> result;
  for (const auto& g : groups) {
    const plane_basis basis(g.points.front(), g.normal);
    std::vector<flat> flats;
    for (const auto p : g.points) {
      flats.push_back(basis.to(p));
    }
    planar_face face{{}, g.normal, g.covered};
    for (const auto p : hull2(std::move(flats))) {
      face.outline.push_back(snapped ? snap(basis.from(p)) : basis.from(p));
    }
    if (face.outline.size() >= 3) result.push_back(std::move(face));
  }
  return result;
}

bool on_surface(const Vec3 point, const Vec3 normal, const std::span<const triangle> skin) {
  return std::ranges::any_of(skin, [&](const triangle& t) {
    const auto n = (t[1] - t[0]).Cross(t[2] - t[0]);
    const float length = n.Length();
    if (length < 1e-8f || n.Dot(normal) < .999f * length || std::abs(n.Dot(point - t[0])) > plane_tolerance * length) return false;
    for (size_t i = 0; i < 3; ++i) {
      const auto a = t[i], b = t[(i + 1) % 3];
      if ((b - a).Cross(point - a).Dot(n) < -.001f * length * (b - a).Length()) return false;
    }
    return true;
  });
}


}
