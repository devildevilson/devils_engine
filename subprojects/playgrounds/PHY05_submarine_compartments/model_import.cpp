#include "model_import.h"

#include <cgltf.h>

#include <algorithm>
#include <cmath>
#include <map>

#include "devils_engine/utils/error.h"

namespace devils_engine::phy05 {
namespace {

using utils::error;
constexpr float epsilon = .0001f;
constexpr size_t water_samples = 65;

Vec3 transform(const std::array<float, 16>& matrix, const Vec3 p) {
  return Vec3(matrix[0], matrix[1], matrix[2]) * p.GetX() + Vec3(matrix[4], matrix[5], matrix[6]) * p.GetY() +
         Vec3(matrix[8], matrix[9], matrix[10]) * p.GetZ() + Vec3(matrix[12], matrix[13], matrix[14]);
}

auto xyz(const Vec3 point) { return std::array{point.GetX(), point.GetY(), point.GetZ()}; }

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
    if (count % 3 || faces.size() + count / 3 > 8192)
      error{}("{}: GLB node '{}' has invalid or excessive triangle count", data->path, name);
    for (size_t index = 0; index < count; index += 3) {
      triangle face;
      for (size_t k = 0; k < face.size(); ++k) {
        const auto vertex = primitive.indices ? cgltf_accessor_read_index(primitive.indices, index + k) : index + k;
        std::array<float, 3> p;
        if (vertex >= positions->count || !cgltf_accessor_read_float(positions, vertex, p.data(), p.size()))
          error{}("{}: GLB node '{}' has an invalid position index {}", data->path, name, vertex);
        face[k] = transform(matrix, Vec3(p[0], p[1], p[2]));
        if (!std::ranges::all_of(xyz(face[k]), [](const float x) { return std::isfinite(x) && std::abs(x) < 256; }))
          error{}("{}: GLB node '{}' has an invalid vertex", data->path, name);
      }
      if ((face[1] - face[0]).Cross(face[2] - face[0]).LengthSq() <= epsilon * epsilon)
        error{}("{}: GLB node '{}' has a degenerate triangle", data->path, name);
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

volume_mesh closed_volume(std::vector<triangle> faces, const std::string_view node) {
  if (faces.size() > 512) error{}("PHY05: GLB volume '{}' exceeds 512 triangles", node);
  struct edge_use { int count = 0; int direction = 0; };
  std::map<std::pair<std::array<float, 3>, std::array<float, 3>>, edge_use> edges;
  const auto extents = extent_of(faces);
  const auto origin = (extents.min + extents.max) / 2;
  double signed_volume = 0;
  for (const auto& [a, b, c] : faces) {
    signed_volume += (a - origin).Dot((b - origin).Cross(c - origin)) / 6.0;
    for (const auto& [first, second] : {std::pair{a, b}, std::pair{b, c}, std::pair{c, a}}) {
      const auto x = xyz(first), y = xyz(second);
      auto& edge = edges[std::minmax(x, y)];
      ++edge.count;
      edge.direction += x < y ? 1 : -1;
    }
  }
  for (const auto& [key, use] : edges) {
    if (use.count != 2 || use.direction != 0)
      error{}("PHY05: GLB volume '{}' is open or has inconsistent face orientation", node);
  }
  if (std::abs(signed_volume) < .001) error{}("PHY05: GLB volume '{}' has zero enclosed volume", node);
  if (signed_volume < 0) {
    for (auto& face : faces) {
      std::swap(face[1], face[2]);
    }
  }
  for (const auto& plane : faces) {
    const auto normal = (plane[1] - plane[0]).Cross(plane[2] - plane[0]).Normalized();
    for (const auto& face : faces) {
      for (const auto vertex : face) {
        if (normal.Dot(vertex - plane[0]) > epsilon)
          error{}("PHY05: GLB volume '{}' must be convex in this slice", node);
      }
    }
  }
  volume_mesh result{extents, std::move(faces), std::vector<float>(water_samples), float(std::abs(signed_volume))};
  const float step = (extents.max.GetY() - extents.min.GetY()) / (water_samples - 1);
  float previous_area = area(result.section(extents.min.GetY()));
  for (size_t i = 1; i < water_samples; ++i) {
    const float y = extents.min.GetY() + step * float(i);
    const float next_area = area(result.section(y));
    const float midpoint_area = area(result.section(y - step / 2));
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

bool volume_mesh::contains(const Vec3 point) const {
  if ((point - extents.min).ReduceMin() < -epsilon || (extents.max - point).ReduceMin() < -epsilon) return false;
  return std::ranges::none_of(faces, [&](const triangle& face) {
    const auto normal = (face[1] - face[0]).Cross(face[2] - face[0]);
    return normal.Dot(point - face[0]) > epsilon * normal.Length();
  });
}

std::vector<Vec3> volume_mesh::section(const float y) const {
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
