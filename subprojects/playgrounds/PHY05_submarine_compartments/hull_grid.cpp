#include "lab.h"
#include "model_import.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <format>
#include <unordered_map>

#include "devils_engine/utils/error.h"

namespace devils_engine::phy05 {
namespace {

using utils::error;

// Точка для определения отсека берётся внутрь от обшивки на этот отступ.
constexpr float label_inset = .06f;
constexpr float label_spacing = .01f;
// Излом сечения: поворот контура больше градуса.
constexpr float corner_turn = .017f;
constexpr float merge_distance = .001f;
// Короче — точки уже склеены; ряды у полюса купола и малого торца бывают в пару миллиметров.
constexpr float shortest_section = .001f;
// Грань модели, вышедшая из плоскости сильнее, режется по диагонали сетки.
constexpr float twist_tolerance = .002f;
constexpr float seam_gap = .002f;
// Соседи по стыку делят отрезок ребра длиннее миллиметра; касание углом соседства не даёт.
constexpr float seam_overlap = .001f;
constexpr float seam_hole = .003f;
constexpr uint32_t chunk_side = 8;

Vec3 load(const JPH::Float3& p) { return Vec3(p); }

JPH::Float3 store(const Vec3 p) {
  JPH::Float3 result;
  p.StoreFloat3(&result);
  return result;
}

Vec3 lerp(const Vec3 a, const Vec3 b, const float t) { return a + (b - a) * t; }

struct row_rails {
  Vec3 p0, p1, q0, q1;
};

row_rails rails_of(const plate_strip& s, const uint32_t row) {
  const auto as = load(s.corners[0]), ae = load(s.corners[1]), bs = load(s.corners[2]), be = load(s.corners[3]);
  const float t0 = float(row) / float(s.rows), t1 = float(row + 1) / float(s.rows);
  return {lerp(as, bs, t0), lerp(ae, be, t0), lerp(as, bs, t1), lerp(ae, be, t1)};
}

uint32_t chunk_rows(const plate_strip& s) { return (s.rows + chunk_side - 1) / chunk_side; }

bool inside(const box& area, const Vec3 point, const float pad) {
  const auto local = area.rotation.Conjugated() * (point - area.centre);
  return (local.Abs() - area.half).ReduceMax() <= pad;
}

std::string format_point(const Vec3 p) { return std::format("({:.3f}, {:.3f}, {:.3f})", p.GetX(), p.GetY(), p.GetZ()); }

// Метка точки обшивки: отсек за ней и арматура в ней.
struct label {
  int room = -1;  // -1 — нет отсека, -2 — несколько
  int cutout = -1;
  bool operator==(const label&) const = default;
};

// Ребро-сечение: прямой отрезок, у которого метки меняются в точках разреза.
struct cut_edge {
  std::vector<float> at;      // доли отрезка, включая 0 и 1
  std::vector<label> labels;  // метка каждого куска
};

class builder {
public:
  builder(std::span<const triangle> skin, std::span<const compartment> rooms, std::span<const plating_cutout> cutouts,
          const float step, const std::string_view source)
    : skin(skin), rooms(rooms), cutouts(cutouts), step(step), source(source), used(cutouts.size()) {
    if (!(step >= .05f && step <= 1)) error{}("{}: plating step {} m must be within 0.05–1 m", source, step);
    for (size_t i = 0; i < rooms.size(); ++i) {
      if (!rooms[i].mesh) error{}("{}: plating needs a volume mesh for every compartment, '{}' has none", source, rooms[i].id);
    }
    for (const auto& t : skin) {
      const auto n = (t[1] - t[0]).Cross(t[2] - t[0]);
      if (n.LengthSq() < 1e-14f) continue;
      // Торец — плоскость поперёк оси; всё наклонное, включая крутые конусы, режется кольцами.
      (std::abs(n.Normalized().GetZ()) > .999f ? caps : tube).push_back(t);
    }
    if (tube.empty()) error{}("{}: the hull has no surface along the boat axis to cut into rings", source);
  }

  hull_grid build() {
    grid.step = step;
    build_tube();
    build_caps();
    build_bulkheads();
    for (size_t i = 0; i < cutouts.size(); ++i) {
      if (!used[i]) error{}("{}: cutout '{}' at {} does not lie on any plating", source, cutouts[i].name, format_point(cutouts[i].area.centre));
    }
    build_seams();
    assign_chunks();
    return std::move(grid);
  }

private:
  std::span<const triangle> skin;
  std::span<const compartment> rooms;
  std::span<const plating_cutout> cutouts;
  float step;
  std::string_view source;
  std::vector<triangle> tube, caps;
  std::vector<bool> used;
  hull_grid grid;
  // Плоские участки переборок: контур и пара отсеков; нужны и для проверки граней объёмов.
  struct bulkhead {
    std::vector<Vec3> outline;
    Vec3 normal;
    size_t inner, outer;
  };
  std::vector<bulkhead> bulkheads;

  label locate(const Vec3 room_probe, const Vec3 cutout_probe, const bool hull, const std::optional<size_t> fixed) const {
    label result;
    if (fixed) {
      result.room = int(*fixed);
    } else {
      for (size_t i = 0; i < rooms.size(); ++i) {
        if (!rooms[i].mesh->contains(room_probe)) continue;
        result.room = result.room == -1 ? int(i) : -2;
      }
    }
    for (size_t i = 0; i < cutouts.size(); ++i) {
      if (cutouts[i].hull == hull && phy05::inside(cutouts[i].area, cutout_probe, 0)) {
        result.cutout = int(i);
        break;
      }
    }
    return result;
  }

  // Зонд отсека стоит в `label_inset` за обшивкой, и у наклонной к границе отсека обшивки разрез
  // по нему сдвинут вдоль отрезка. Граница отсека на самом отрезке — пересечение с гранью его части.
  float snap_to_volume(const Vec3 a, const Vec3 b, const float at) const {
    const auto along = b - a;
    const float length = along.Length();
    float best = at, nearest = label_inset;
    for (const auto& room : rooms) {
      for (const auto& part : room.mesh->parts) {
        for (const auto& [normal, offset] : part.planes) {
          const float rate = normal.Dot(along);
          if (std::abs(rate) < 1e-6f * length) continue;
          const float t = (offset - normal.Dot(a)) / rate;
          if (t < 0 || t > 1 || std::abs(t - at) * length >= nearest || !part.contains(a + along * t)) continue;
          best = t;
          nearest = std::abs(t - at) * length;
        }
      }
    }
    return best;
  }

  // Край выреза на отрезке a→b: грань коробки выреза ближе `label_inset` к найденной доле.
  // Зонд стоит внутри полосы, а не на её ряду: у сужающегося контура доля хорды на высоте зонда
  // и на ряду — разные точки, и без привязки край проёма ступенькой уходит на сантиметры.
  float snap_to_cutout(const Vec3 a, const Vec3 b, const float at, const size_t which) const {
    const auto& area = cutouts[which].area;
    const auto back = area.rotation.Conjugated();
    const auto from = back * (a - area.centre), along = back * (b - a);
    const float length = along.Length();
    float best = at, nearest = label_inset;
    for (uint32_t axis = 0; axis < 3; ++axis) {
      const float rate = along[axis];
      if (std::abs(rate) < 1e-6f * length) continue;
      for (const float side : {-1.0f, 1.0f}) {
        const float t = (side * area.half[axis] - from[axis]) / rate;
        if (t < 0 || t > 1 || std::abs(t - at) * length >= nearest) continue;
        const auto point = from + along * t;
        if ((point.Abs() - area.half).ReduceMax() > 1e-4f) continue;
        best = t;
        nearest = std::abs(t - at) * length;
      }
    }
    return best;
  }

  // Разрез отрезка a→b по меткам; `probe(t)` возвращает метку в доле t.
  template <typename Probe>
  cut_edge cut(const Vec3 a, const Vec3 b, const Probe& probe) const {
    const float length = (b - a).Length();
    const int samples = std::max(2, int(std::ceil(length / label_spacing)) + 1);
    cut_edge result{{0}, {}};
    label current = probe(.5f / float(samples));
    result.labels.push_back(current);
    float previous = 0;
    for (int i = 1; i < samples; ++i) {
      const float t = (float(i) + .5f) / float(samples);
      const auto next = probe(std::min(t, 1.0f));
      if (next == current) {
        previous = t;
        continue;
      }
      float lo = previous, hi = t;
      for (int k = 0; k < 24; ++k) {
        const float mid = (lo + hi) / 2;
        (probe(mid) == current ? lo : hi) = mid;
      }
      const float found = (lo + hi) / 2;
      const int cutout = current.cutout >= 0 ? current.cutout : next.cutout;
      const float at = next.room != current.room ? snap_to_volume(a, b, found) :
                       current.cutout != next.cutout ? snap_to_cutout(a, b, found, size_t(cutout)) : found;
      if (length * (at - result.at.back()) < merge_distance) {
        result.labels.back() = next;
      } else {
        result.at.push_back(at);
        result.labels.push_back(next);
      }
      current = next;
      previous = t;
    }
    if (result.at.size() > 1 && length * (1 - result.at.back()) < merge_distance) {
      result.at.pop_back();
      result.labels.pop_back();
    }
    result.at.push_back(1);
    return result;
  }

  // Полоса между отрезками A и B одной секции: ряды по длине боковых рёбер, ячейки по длине рёбер рядов.
  void add_strip(const std::string& name, const Vec3 as, const Vec3 ae, const Vec3 bs, const Vec3 be, const label& kind,
                 const std::optional<size_t> outer) {
    if (kind.cutout >= 0) {
      used[size_t(kind.cutout)] = true;
      return;
    }
    const auto middle = (as + ae + bs + be) / 4;
    if (kind.room < 0)
      error{}("{}: plating '{}' at {} has {}", source, name, format_point(middle),
              kind.room == -1 ? "no compartment volume behind it; every part of the hull must be reached by a volume"
                              : "several compartment volumes behind it; volumes of different compartments must not overlap");
    plate_strip strip;
    strip.name = outer ? std::format("{}/{} bulkhead", rooms[size_t(kind.room)].id, rooms[*outer].id)
                       : std::format("{} hull", rooms[size_t(kind.room)].id);
    strip.corners = {store(as), store(ae), store(bs), store(be)};
    strip.inner = region(kind.room);
    strip.outer = outer ? region(*outer) : region::outside;
    const float side = ((bs - as).Length() + (be - ae).Length()) / 2;
    if ((ae - as).Length() + (be - bs).Length() < merge_distance || side < merge_distance)
      error{}("{}: plating '{}' at {} collapses to a line", source, name, format_point(middle));
    strip.rows = uint32_t(std::max(1L, std::lround(side / step)));
    strip.first_row = uint32_t(grid.rows.size());
    strip.first_cell = uint32_t(grid.size());
    uint32_t cells = 0;
    for (uint32_t r = 0; r < strip.rows; ++r) {
      const auto [p0, p1, q0, q1] = rails_of(strip, r);
      const float width = ((p1 - p0).Length() + (q1 - q0).Length()) / 2;
      const auto count = uint32_t(std::max(1L, std::lround(width / step)));
      if (count > 0xffff) error{}("{}: plating '{}' row is {} m long", source, name, width);
      grid.rows.push_back({strip.first_cell + cells, uint16_t(count)});
      cells += count;
    }
    strip.cells = cells;
    grid.strips.push_back(std::move(strip));
  }

  // Замкнутое сечение трубы корпуса в плоскости Z = z: вершины изломов против часовой стрелки.
  // Полоса трубы между соседними кольцами. Вершин внутри полосы нет, поэтому рёбра меша, которые
  // пересекают её середину, доходят до обоих колец, и точка ребра на кольце A соответствует его точке
  // на кольце B. Угол, совпавший с соседом на одном кольце, рождается или умирает внутри полосы
  // (рубка, полюс купола): его кусок полосы — треугольник.
  struct band_rings {
    std::vector<Vec3> a, b;
  };

  band_rings band(const float za, const float zb) const {
    const float z = (za + zb) / 2;
    using point_key = std::array<uint32_t, 3>;
    const auto key_of = [](const Vec3 p) {
      return point_key{std::bit_cast<uint32_t>(p.GetX()), std::bit_cast<uint32_t>(p.GetY()), std::bit_cast<uint32_t>(p.GetZ())};
    };
    // Ребро задаётся концами; `low` ниже середины полосы, `high` выше.
    struct crossing {
      std::pair<point_key, point_key> key;
      Vec3 low, high;
    };
    const auto on_ring = [](const crossing& c, const float level) {
      auto p = lerp(c.low, c.high, (level - c.low.GetZ()) / (c.high.GetZ() - c.low.GetZ()));
      p.SetZ(level);
      return p;
    };
    std::vector<std::array<crossing, 2>> segments;
    for (const auto& t : tube) {
      std::array<crossing, 2> hit;
      int count = 0;
      for (int e = 0; e < 3; ++e) {
        auto a = t[size_t(e)], b = t[size_t(e + 1) % 3];
        if ((a.GetZ() >= z) == (b.GetZ() >= z)) continue;
        if (a.GetZ() > b.GetZ()) std::swap(a, b);
        if (count < 2) hit[size_t(count)] = {{key_of(a), key_of(b)}, a, b};
        ++count;
      }
      if (count == 2) segments.push_back(hit);
    }
    if (segments.size() < 3)
      error{}("{}: the hull section at Z {} has {} edges and does not enclose the boat; the hull must be one closed tube "
              "along Z", source, z, segments.size());
    struct key_hash {
      size_t operator()(const std::pair<point_key, point_key>& k) const {
        size_t h = 0;
        for (const auto v : k.first) h = h * 1000003u ^ v;
        for (const auto v : k.second) h = h * 1000003u ^ v;
        return h;
      }
    };
    std::unordered_map<std::pair<point_key, point_key>, std::vector<size_t>, key_hash> ends;
    for (size_t i = 0; i < segments.size(); ++i) {
      ends[segments[i][0].key].push_back(i);
      ends[segments[i][1].key].push_back(i);
    }
    std::vector<bool> taken(segments.size());
    std::vector<crossing> loop{segments[0][0]};
    auto tip = segments[0][1];
    taken[0] = true;
    for (size_t walked = 1; walked < segments.size(); ++walked) {
      loop.push_back(tip);
      const auto& candidates = ends[tip.key];
      const auto next = std::ranges::find_if(candidates, [&](const size_t i) { return !taken[i]; });
      if (next == candidates.end() && tip.key == loop.front().key) {
        const auto other = size_t(std::ranges::find(taken, false) - taken.begin());
        error{}("{}: the hull section at Z {} has a second loop near {}: the hull must be one closed tube with one loop "
                "in every section; fins, rudders, screws and other appendages are separate GLB nodes in "
                "`imported.appendages`", source, z, format_point(on_ring(segments[other][0], z)));
      }
      if (next == candidates.end())
        error{}("{}: the hull section at Z {} breaks at {}: the hull surface has an open edge or a T-junction there",
                source, z, format_point(on_ring(tip, z)));
      taken[*next] = true;
      const auto& seg = segments[*next];
      tip = seg[0].key == tip.key ? seg[1] : seg[0];
    }
    if (tip.key != loop.front().key)
      error{}("{}: the hull section at Z {} does not close back at {}: the hull surface has an open edge", source, z,
              format_point(on_ring(loop.front(), z)));
    float area = 0;
    for (size_t i = 0; i < loop.size(); ++i) {
      const auto p = on_ring(loop[i], z), q = on_ring(loop[(i + 1) % loop.size()], z);
      area += p.GetX() * q.GetY() - q.GetX() * p.GetY();
    }
    if (area < 0) std::ranges::reverse(loop);
    band_rings result;
    for (const auto& c : loop) {
      result.a.push_back(on_ring(c, za));
      result.b.push_back(on_ring(c, zb));
    }
    // Точка без излома на обоих кольцах выбрасывается; совпавшая с соседом — излом без длины.
    const auto straight = [](const std::vector<Vec3>& ring, const size_t prev, const size_t i, const size_t next) {
      const auto u = ring[i] - ring[prev], w = ring[next] - ring[i];
      if (u.Length() <= .0005f || w.Length() <= .0005f) return true;
      return std::acos(std::clamp(u.Normalized().Dot(w.Normalized()), -1.0f, 1.0f)) < corner_turn;
    };
    bool changed = true;
    while (changed && result.a.size() > 3) {
      changed = false;
      const size_t n = result.a.size();
      for (size_t i = 0; i < n; ++i) {
        const size_t prev = (i + n - 1) % n, next = (i + 1) % n;
        if (straight(result.a, prev, i, next) && straight(result.b, prev, i, next)) {
          result.a.erase(result.a.begin() + ptrdiff_t(i));
          result.b.erase(result.b.begin() + ptrdiff_t(i));
          changed = true;
          break;
        }
      }
    }
    // Начало обхода — верхняя вершина кольца, при равенстве левая: одинаково на любом компиляторе.
    // У полюса кольцо стянуто в точку, тогда начало берётся по другому кольцу.
    const auto spread = [](const std::vector<Vec3>& ring) {
      float most = 0;
      for (const auto p : ring) most = std::max(most, (p - ring.front()).Length());
      return most;
    };
    const auto& lead = spread(result.a) >= spread(result.b) ? result.a : result.b;
    const auto top = size_t(std::ranges::max_element(lead, {}, [](const Vec3 p) {
      return std::pair{std::llround(double(p.GetY()) * 1e4), -std::llround(double(p.GetX()) * 1e4)};
    }) - lead.begin());
    std::ranges::rotate(result.a, result.a.begin() + ptrdiff_t(top));
    std::ranges::rotate(result.b, result.b.begin() + ptrdiff_t(top));
    return result;
  }

  bool on_tube(const Vec3 p) const {
    return std::ranges::any_of(tube, [&](const triangle& t) {
      const auto n = (t[1] - t[0]).Cross(t[2] - t[0]);
      const float length = n.Length();
      if (length < 1e-9f || std::abs(n.Dot(p - t[0])) > .001f * length) return false;
      for (size_t i = 0; i < 3; ++i) {
        if ((t[(i + 1) % 3] - t[i]).Cross(p - t[i]).Dot(n) < -1e-6f * length) return false;
      }
      return true;
    });
  }

  void build_tube() {
    std::vector<float> stations;
    float z0 = 1e9f, z1 = -1e9f;
    for (const auto& t : tube) {
      for (const auto p : t) {
        z0 = std::min(z0, p.GetZ());
        z1 = std::max(z1, p.GetZ());
        stations.push_back(p.GetZ());
      }
    }
    for (const auto& room : rooms) {
      for (const auto& t : room.mesh->faces) {
        for (const auto p : t) {
          stations.push_back(p.GetZ());
        }
      }
    }
    for (const auto& cut : cutouts) {
      if (!cut.hull) continue;
      float lo = 1e9f, hi = -1e9f;
      for (int k = 0; k < 8; ++k) {
        const Vec3 corner((k & 1) ? 1.f : -1.f, (k & 2) ? 1.f : -1.f, (k & 4) ? 1.f : -1.f);
        const float z = (cut.area.centre + cut.area.rotation * (corner * cut.area.half)).GetZ();
        lo = std::min(lo, z);
        hi = std::max(hi, z);
      }
      // Арматура на торце не режет кольца трубы.
      if (hi - lo < .5f * step && (lo <= z0 + .01f || hi >= z1 - .01f)) continue;
      stations.push_back(lo);
      stations.push_back(hi);
    }
    std::ranges::sort(stations);
    std::vector<float> rings;
    for (const float z : stations) {
      if (z < z0 - merge_distance || z > z1 + merge_distance) continue;
      const float clamped = std::clamp(z, z0, z1);
      if (rings.empty() || clamped - rings.back() > merge_distance) rings.push_back(clamped);
    }
    for (size_t k = 0; k + 1 < rings.size(); ++k) {
      const float za = rings[k], zb = rings[k + 1];
      if (zb - za < shortest_section)
        error{}("{}: hull vertex rings at Z {} and {} are {} m apart, less than {} m: hull, volume or cutout vertices "
                "nearly coincide along the boat; merge them or move them apart", source, za, zb, zb - za, shortest_section);
      const auto [a, b] = band(za, zb);
      const float inside_z = std::min(.03f, (zb - za) / 3);
      // Точка проверки отсека — внутрь сечения на 6 см, но не дальше трети его вписанного радиуса:
      // у купола сечение у полюса меньше отступа.
      const auto inradius = [](const std::vector<Vec3>& ring) {
        float doubled = 0, perimeter = 0;
        for (size_t i = 0; i < ring.size(); ++i) {
          const auto p = ring[i], q = ring[(i + 1) % ring.size()];
          doubled += p.GetX() * q.GetY() - q.GetX() * p.GetY();
          perimeter += (q - p).Length();
        }
        return std::abs(doubled) / std::max(perimeter, 1e-6f);
      };
      const float inset_a = std::min(label_inset, inradius(a) / 3), inset_b = std::min(label_inset, inradius(b) / 3);
      for (size_t i = 0; i < a.size(); ++i) {
        const auto as = a[i], ae = a[(i + 1) % a.size()], bs = b[i], be = b[(i + 1) % b.size()];
        // Точка проверки — на самой ленте чуть внутрь от кольца: на крутом конусе у полюса
        // поверхность за несколько сантиметров по Z уходит от кольца дальше отступа.
        const float fraction = inside_z / (zb - za);
        const auto probe_on = [&](const Vec3 s, const Vec3 e, const Vec3 os, const Vec3 oe, const float inset) {
          const auto along = e - s;
          const auto inward = Vec3(-along.GetY(), along.GetX(), 0).Normalized() * inset;
          return [this, s, e, os, oe, fraction, inward](const float t) {
            const auto p = lerp(lerp(s, e, t), lerp(os, oe, t), fraction);
            return locate(p + inward, p, true, std::nullopt);
          };
        };
        // Сторона, стянутая в точку (угол рождается или умирает), берёт разрез другой стороны.
        const bool point_a = (ae - as).Length() < merge_distance, point_b = (be - bs).Length() < merge_distance;
        if (point_a && point_b) continue;
        auto lower = point_a ? cut_edge{} : cut(as, ae, probe_on(as, ae, bs, be, inset_a));
        auto upper = point_b ? cut_edge{} : cut(bs, be, probe_on(bs, be, as, ae, inset_b));
        if (point_a) lower = upper;
        if (point_b) upper = lower;
        // Скрученная грань модели — два треугольника; полосы идут по ним, а не по билинейной поверхности.
        const auto plane = (ae - as).Cross(bs - as);
        if (plane.LengthSq() > 1e-12f && std::abs(plane.Normalized().Dot(be - as)) > twist_tolerance) {
          if (lower.labels.size() != 1 || upper.labels != lower.labels)
            error{}("{}: twisted hull facet between Z {} and {} near {} crosses a compartment or cutout boundary; "
                    "make the facet flat or end the boundary at a hull vertex ring", source, za, zb, format_point((as + be) / 2));
          if (on_tube((as + be) / 2)) {
            add_strip("hull", as, ae, be, be, lower.labels[0], std::nullopt);
            add_strip("hull", as, as, bs, be, lower.labels[0], std::nullopt);
          } else {
            add_strip("hull", as, ae, bs, bs, lower.labels[0], std::nullopt);
            add_strip("hull", ae, ae, bs, be, lower.labels[0], std::nullopt);
          }
          continue;
        }
        if (lower.labels != upper.labels)
          error{}("{}: plating between Z {} and {} changes compartment or cutout along the hull near {}; "
                  "add a hull vertex ring there", source, za, zb, format_point((as + ae) / 2));
        for (size_t j = 0; j + 1 < lower.at.size(); ++j) {
          add_strip("hull", lerp(as, ae, lower.at[j]), lerp(as, ae, lower.at[j + 1]),
                    lerp(bs, be, upper.at[j]), lerp(bs, be, upper.at[j + 1]), lower.labels[j], std::nullopt);
        }
      }
    }
  }

  // Плоский выпуклый участок: ряды по оси v (вверх, а на горизонтали — вдоль Z), ячейки по u.
  void build_planar(const std::string& name, std::vector<Vec3> outline, const Vec3 normal, const bool hull,
                    const std::optional<size_t> fixed_inner, const std::optional<size_t> outer) {
    const auto axis = std::abs(normal.GetY()) < .9f ? Vec3::sAxisY() : Vec3::sAxisZ();
    const auto v = (axis - normal * axis.Dot(normal)).Normalized();
    const auto u = v.Cross(normal);
    const auto origin = outline.front();
    struct flat {
      float u, v;
    };
    std::vector<flat> polygon;
    for (const auto p : outline) {
      polygon.push_back({(p - origin).Dot(u), (p - origin).Dot(v)});
    }
    const auto at = [&](const float pu, const float pv) { return origin + u * pu + v * pv; };
    std::vector<float> levels;
    float v0 = 1e9f, v1 = -1e9f;
    for (const auto p : polygon) {
      levels.push_back(p.v);
      v0 = std::min(v0, p.v);
      v1 = std::max(v1, p.v);
    }
    const float plane = normal.Dot(origin);
    for (const auto& cut : cutouts) {
      if (cut.hull != hull) continue;
      const auto& b = cut.area;
      float lo = 1e9f, hi = -1e9f, nlo = 1e9f, nhi = -1e9f;
      for (int k = 0; k < 8; ++k) {
        const Vec3 corner((k & 1) ? 1.f : -1.f, (k & 2) ? 1.f : -1.f, (k & 4) ? 1.f : -1.f);
        const auto p = b.centre + b.rotation * (corner * b.half);
        lo = std::min(lo, (p - origin).Dot(v));
        hi = std::max(hi, (p - origin).Dot(v));
        nlo = std::min(nlo, normal.Dot(p) - plane);
        nhi = std::max(nhi, normal.Dot(p) - plane);
      }
      if (nlo > 0 || nhi < 0) continue;
      levels.push_back(lo);
      levels.push_back(hi);
    }
    if (!fixed_inner) {
      for (const auto& room : rooms) {
        for (const auto& t : room.mesh->faces) {
          for (const auto p : t) {
            if (std::abs(normal.Dot(p) - plane) < merge_distance) levels.push_back((p - origin).Dot(v));
          }
        }
      }
    }
    std::ranges::sort(levels);
    std::vector<float> rows;
    for (const float level : levels) {
      if (level < v0 - merge_distance || level > v1 + merge_distance) continue;
      const float clamped = std::clamp(level, v0, v1);
      if (rows.empty() || clamped - rows.back() > merge_distance) rows.push_back(clamped);
    }
    const auto chord = [&](const float level) {
      float lo = 1e9f, hi = -1e9f;
      for (size_t i = 0; i < polygon.size(); ++i) {
        const auto p = polygon[i], q = polygon[(i + 1) % polygon.size()];
        if ((p.v >= level) == (q.v >= level)) continue;
        const float x = p.u + (q.u - p.u) * ((level - p.v) / (q.v - p.v));
        lo = std::min(lo, x);
        hi = std::max(hi, x);
      }
      if (lo > hi) error{}("{}: {} outline does not cross height {}", source, name, level);
      return std::pair{lo, hi};
    };
    for (size_t k = 0; k + 1 < rows.size(); ++k) {
      const float va = rows[k], vb = rows[k + 1];
      const float nudge = std::min(1e-4f, (vb - va) / 4);
      if (vb - va < shortest_section)
        error{}("{}: {} near {} has rows {} m apart, less than {} m: hull, volume or cutout vertices nearly "
                "coincide there; merge them or move them apart", source, name, format_point(at(chord(va + nudge).first, va)),
                vb - va, shortest_section);
      const auto [a0, a1] = chord(va + nudge);
      const auto [b0, b1] = chord(vb - nudge);
      const float inside_v = std::min(.03f, (vb - va) / 3);
      // Зонд стоит внутри полосы на линейчатой поверхности между хордами: у сужающегося контура
      // хорда своего ряда на высоте зонда уже выходит за край.
      const auto probe_on = [&](const float fraction) {
        return [this, &at, a0, a1, b0, b1, va, vb, fraction, normal, hull, fixed_inner](const float t) {
          const float s = a0 + (b0 - a0) * fraction, e = a1 + (b1 - a1) * fraction;
          const auto p = at(s + (e - s) * t, va + (vb - va) * fraction);
          return locate(p - normal * label_inset, p, hull, fixed_inner);
        };
      };
      const float fraction = inside_v / (vb - va);
      const auto lower = cut(at(a0, va), at(a1, va), probe_on(fraction));
      const auto upper = cut(at(b0, vb), at(b1, vb), probe_on(1 - fraction));
      if (lower.labels != upper.labels)
        error{}("{}: {} near {} changes compartment or cutout between the rows {} and {}; a compartment or "
                "cutout boundary that crosses a flat face must run along a row: put a volume vertex at its corner",
                source, name, format_point(at((a0 + a1 + b0 + b1) / 4, (va + vb) / 2)), format_point(at(a0, va)),
                format_point(at(b0, vb)));
      for (size_t j = 0; j + 1 < lower.at.size(); ++j) {
        const auto lerp1 = [](const float s, const float e, const float t) { return s + (e - s) * t; };
        add_strip(name, at(lerp1(a0, a1, lower.at[j]), va), at(lerp1(a0, a1, lower.at[j + 1]), va),
                  at(lerp1(b0, b1, upper.at[j]), vb), at(lerp1(b0, b1, upper.at[j + 1]), vb), lower.labels[j], outer);
      }
    }
  }

  void build_caps() {
    for (const auto& face : planar_faces(caps, false)) {
      // Плоский участок обшивки поперёк оси режется как один выпуклый многоугольник.
      const float outline = polygon_area(face.outline, face.normal);
      if (outline - face.covered > .001f + .005f * outline)
        error{}("{}: the flat hull face across the boat axis at Z {:.3f} is not one convex polygon: its triangles cover "
                "{:.3f} m² of the {:.3f} m² outline; give it a hull vertex ring or split it into convex faces",
                source, face.outline[0].GetZ(), face.covered, outline);
      build_planar("hull end", face.outline, face.normal, true, std::nullopt, std::nullopt);
    }
  }

  void build_bulkheads() {
    // Плоские грани берутся по выпуклым частям объёма: у части каждая плоскость — одна выпуклая грань.
    std::vector<std::vector<planar_face>> faces;
    std::vector<std::vector<size_t>> part_of;
    for (const auto& room : rooms) {
      auto& list = faces.emplace_back();
      auto& owner = part_of.emplace_back();
      for (size_t k = 0; k < room.mesh->parts.size(); ++k) {
        for (auto& face : planar_faces(room.mesh->parts[k].faces, false)) {
          list.push_back(std::move(face));
          owner.push_back(k);
        }
      }
    }
    // Общая грань двух частей одного отсека — внутренняя: обшивки на ней нет.
    std::vector<bulkhead> internal;
    for (size_t i = 0; i < rooms.size(); ++i) {
      for (size_t a = 0; a < faces[i].size(); ++a) {
        for (size_t b = a + 1; b < faces[i].size(); ++b) {
          const auto& fa = faces[i][a];
          const auto& fb = faces[i][b];
          if (part_of[i][a] == part_of[i][b] || fa.normal.Dot(fb.normal) > -.9999f ||
              std::abs(fa.normal.Dot(fa.outline[0] - fb.outline[0])) > .002f) continue;
          auto shared = clip_convex(fa.outline, fb.outline, fa.normal);
          if (shared.size() < 3 || polygon_area(shared, fa.normal) < 1e-4f) continue;
          internal.push_back({std::move(shared), fa.normal, i, i});
        }
      }
    }
    for (size_t i = 0; i < rooms.size(); ++i) {
      for (size_t j = i + 1; j < rooms.size(); ++j) {
        for (const auto& fa : faces[i]) {
          for (const auto& fb : faces[j]) {
            if (fa.normal.Dot(fb.normal) > -.9999f || std::abs(fa.normal.Dot(fa.outline[0] - fb.outline[0])) > .002f) continue;
            auto shared = clip_convex(fa.outline, fb.outline, fa.normal);
            if (shared.size() < 3 || polygon_area(shared, fa.normal) < 1e-4f) continue;
            build_planar(std::format("{}/{} bulkhead", rooms[i].id, rooms[j].id), shared, fa.normal, false, i, j);
            bulkheads.push_back({std::move(shared), fa.normal, i, j});
          }
        }
      }
    }
    // Каждая грань объёма лежит на обшивке или на переборке: корпус доступен изнутри везде.
    for (size_t i = 0; i < rooms.size(); ++i) {
      for (const auto& face : faces[i]) {
        const auto& outline = face.outline;
        auto centroid = Vec3::sZero();
        for (const auto p : outline) centroid += p;
        centroid /= float(outline.size());
        std::vector<Vec3> samples{centroid};
        for (size_t k = 0; k < outline.size(); ++k) {
          const auto p = outline[k], q = outline[(k + 1) % outline.size()];
          for (int s = 0; s < 8; ++s) {
            const auto edge = lerp(p, q, (float(s) + .5f) / 8);
            samples.push_back(edge + (centroid - edge).NormalizedOr(Vec3::sZero()) * .02f);
          }
          samples.push_back(p + (centroid - p).NormalizedOr(Vec3::sZero()) * .03f);
        }
        for (const auto p : samples) {
          if (on_surface(p, face.normal, skin)) continue;
          const auto on = [&](const bulkhead& b) {
            return (b.inner == i || b.outer == i) && std::abs(b.normal.Dot(face.normal)) > .9999f &&
                   std::abs(b.normal.Dot(p - b.outline[0])) < .002f && contains_convex(b.outline, b.normal, p);
          };
          const bool shared = std::ranges::any_of(bulkheads, on) || std::ranges::any_of(internal, on);
          if (!shared)
            error{}("{}: compartment '{}' volume face at {} touches neither the hull nor another compartment; "
                    "the volume must reach the plating", source, rooms[i].id, format_point(p));
        }
      }
    }
  }

  static float polygon_area(const std::span<const Vec3> outline, const Vec3 normal) {
    auto sum = Vec3::sZero();
    for (size_t i = 2; i < outline.size(); ++i) {
      sum += (outline[i - 1] - outline[0]).Cross(outline[i] - outline[0]);
    }
    return sum.Dot(normal) / 2;
  }

  static bool contains_convex(const std::span<const Vec3> outline, const Vec3 normal, const Vec3 p) {
    for (size_t i = 0; i < outline.size(); ++i) {
      const auto a = outline[i], b = outline[(i + 1) % outline.size()];
      if ((b - a).Cross(p - a).Dot(normal) < -1e-5f) return false;
    }
    return true;
  }

  // Пересечение двух выпуклых контуров одной плоскости; `other` обходит против `normal`.
  static std::vector<Vec3> clip_convex(const std::span<const Vec3> subject, const std::span<const Vec3> other, const Vec3 normal) {
    std::vector<Vec3> clip_with(other.rbegin(), other.rend());
    std::vector<Vec3> result(subject.begin(), subject.end());
    for (size_t i = 0; i < clip_with.size() && result.size() >= 3; ++i) {
      const auto a = clip_with[i], b = clip_with[(i + 1) % clip_with.size()];
      const auto side = [&](const Vec3 p) { return (b - a).Cross(p - a).Dot(normal); };
      std::vector<Vec3> next;
      for (size_t k = 0; k < result.size(); ++k) {
        const auto p = result[k], q = result[(k + 1) % result.size()];
        const float dp = side(p), dq = side(q);
        if (dp >= -1e-6f) next.push_back(p);
        if ((dp < -1e-6f) != (dq < -1e-6f)) next.push_back(p + (q - p) * (dp / (dp - dq)));
      }
      result = std::move(next);
    }
    std::vector<Vec3> clean;
    for (const auto p : result) {
      if (clean.empty() || (p - clean.back()).Length() > .0005f) clean.push_back(p);
    }
    while (clean.size() > 1 && (clean.front() - clean.back()).Length() <= .0005f) clean.pop_back();
    return clean;
  }

  // Стыки полос: граничные рёбра, лежащие на одной прямой с перекрытием. Непокрытый участок
  // ребра допустим только у арматуры.
  void build_seams() {
    struct edge {
      Vec3 a, b;
      tile cell;
      uint32_t strip;
    };
    std::vector<edge> edges;
    for (uint32_t s = 0; s < grid.strips.size(); ++s) {
      const auto& strip = grid.strips[s];
      for (uint32_t r = 0; r < strip.rows; ++r) {
        const auto& row = grid.rows[strip.first_row + r];
        const auto [p0, p1, q0, q1] = rails_of(strip, r);
        const float n = float(row.cells);
        for (uint32_t c = 0; c < row.cells; ++c) {
          const auto cell = tile(row.first_cell + c);
          if (r == 0) edges.push_back({lerp(p0, p1, float(c) / n), lerp(p0, p1, float(c + 1) / n), cell, s});
          if (r + 1 == strip.rows) edges.push_back({lerp(q0, q1, float(c) / n), lerp(q0, q1, float(c + 1) / n), cell, s});
        }
        edges.push_back({p0, q0, tile(row.first_cell), s});
        edges.push_back({p1, q1, tile(row.first_cell + row.cells - 1), s});
      }
    }
    constexpr float bucket = .25f;
    using key = std::array<int32_t, 3>;
    struct key_hash {
      size_t operator()(const key& k) const { return size_t(k[0]) * 73856093u ^ size_t(k[1]) * 19349663u ^ size_t(k[2]) * 83492791u; }
    };
    std::unordered_map<key, std::vector<uint32_t>, key_hash> buckets;
    const auto key_of = [&](const Vec3 p) {
      return key{int32_t(std::floor(p.GetX() / bucket)), int32_t(std::floor(p.GetY() / bucket)), int32_t(std::floor(p.GetZ() / bucket))};
    };
    // Ребро лежит во всех корзинах вдоль себя: боковое ребро полосы бывает длиной в отсек, а его
    // сосед — коротким ребром ячейки у дальнего конца.
    const auto keys_along = [&](const edge& e, std::vector<key>& out) {
      out.clear();
      const int pieces = std::max(1, int(std::ceil((e.b - e.a).Length() / (bucket / 2))));
      for (int i = 0; i <= pieces; ++i) out.push_back(key_of(lerp(e.a, e.b, float(i) / float(pieces))));
      std::ranges::sort(out);
      out.erase(std::unique(out.begin(), out.end()), out.end());
    };
    std::vector<key> keys;
    for (uint32_t i = 0; i < edges.size(); ++i) {
      keys_along(edges[i], keys);
      for (const auto& k : keys) buckets[k].push_back(i);
    }
    std::vector<std::pair<float, float>> covered;
    std::vector<uint32_t> near;
    for (const auto& e : edges) {
      const auto along = e.b - e.a;
      const float length = along.Length();
      if (length < 1e-5f) continue;
      const auto dir = along / length;
      covered.clear();
      near.clear();
      keys_along(e, keys);
      for (const auto& k : keys) {
        for (int dx = -1; dx <= 1; ++dx) {
          for (int dy = -1; dy <= 1; ++dy) {
            for (int dz = -1; dz <= 1; ++dz) {
              const auto found = buckets.find({k[0] + dx, k[1] + dy, k[2] + dz});
              if (found != buckets.end()) near.insert(near.end(), found->second.begin(), found->second.end());
            }
          }
        }
      }
      std::ranges::sort(near);
      near.erase(std::unique(near.begin(), near.end()), near.end());
      for (const auto j : near) {
        const auto& o = edges[j];
        if (o.strip == e.strip) continue;
        const auto oa = o.a - e.a, ob = o.b - e.a;
        if (oa.Cross(dir).Length() > seam_gap || ob.Cross(dir).Length() > seam_gap) continue;
        const float t0 = std::max(0.0f, std::min(oa.Dot(dir), ob.Dot(dir)));
        const float t1 = std::min(length, std::max(oa.Dot(dir), ob.Dot(dir)));
        if (t1 <= t0) continue;
        covered.push_back({t0, t1});
        if (t1 - t0 >= seam_overlap) grid.seams.push_back({e.cell, o.cell});
      }
      std::ranges::sort(covered);
      float reach = 0;
      const auto check_gap = [&](const float from, const float to) {
        if (to - from <= seam_hole) return;
        const auto middle = e.a + dir * ((from + to) / 2);
        if (std::ranges::any_of(cutouts, [&](const plating_cutout& c) { return phy05::inside(c.area, middle, .03f); })) return;
        error{}("{}: plating '{}' edge at {} has no neighbour across it; the hull is not closed there",
                source, grid.strips[e.strip].name, format_point(middle));
      };
      for (const auto [t0, t1] : covered) {
        check_gap(reach, t0);
        reach = std::max(reach, t1);
      }
      check_gap(reach, length);
    }
    std::ranges::sort(grid.seams);
    grid.seams.erase(std::unique(grid.seams.begin(), grid.seams.end()), grid.seams.end());
  }

  void assign_chunks() {
    uint32_t next = 0;
    for (auto& strip : grid.strips) {
      uint16_t widest = 0;
      for (uint32_t r = 0; r < strip.rows; ++r) {
        widest = std::max(widest, grid.rows[strip.first_row + r].cells);
      }
      strip.first_chunk = next;
      strip.chunk_columns = uint16_t((widest + chunk_side - 1) / chunk_side);
      next += chunk_rows(strip) * strip.chunk_columns;
    }
    grid.chunks = next;
  }
};

}

const plate_strip& hull_grid::strip(const tile which) const {
  const auto it = std::ranges::upper_bound(strips, uint32_t(which), {}, &plate_strip::first_cell);
  return *(it - 1);
}

cell_place hull_grid::place(const tile which) const {
  const auto i = uint32_t(which);
  if (i >= size()) utils::error{}("PHY05: hull cell {} is outside the grid of {}", i, size());
  const auto& s = strip(which);
  const auto first = rows.begin() + s.first_row;
  const auto it = std::upper_bound(first, first + s.rows, i, [](const uint32_t v, const plate_row& r) { return v < r.first_cell; }) - 1;
  return {uint32_t(&s - strips.data()), uint32_t(it - first), i - it->first_cell};
}

std::array<Vec3, 4> hull_grid::corners(const tile which) const {
  const auto [si, r, c] = place(which);
  const auto& s = strips[si];
  const float n = float(rows[s.first_row + r].cells);
  const auto [p0, p1, q0, q1] = rails_of(s, r);
  return {lerp(p0, p1, float(c) / n), lerp(p0, p1, float(c + 1) / n), lerp(q0, q1, float(c + 1) / n), lerp(q0, q1, float(c) / n)};
}

tile hull_grid::in_row(const tile which, const Vec3 point) const {
  const auto [si, r, c] = place(which);
  const auto& s = strips[si];
  const auto& row = rows[s.first_row + r];
  const auto [p0, p1, q0, q1] = rails_of(s, r);
  const auto m0 = (p0 + q0) / 2, line = (p1 + q1) / 2 - m0;
  const float t = line.LengthSq() > 1e-12f ? (point - m0).Dot(line) / line.LengthSq() : 0.0f;
  const auto column = uint32_t(std::clamp(int64_t(std::floor(t * float(row.cells))), int64_t(0), int64_t(row.cells) - 1));
  return tile(row.first_cell + column);
}

Vec3 hull_grid::centre(const tile which) const {
  const auto k = corners(which);
  return (k[0] + k[1] + k[2] + k[3]) / 4;
}

Vec3 hull_grid::outward(const tile which) const {
  const auto k = corners(which);
  const auto& c = strip(which).corners;
  const auto normal = (k[2] - k[0]).Cross(k[3] - k[1]);
  // Полоса-треугольник: обход углов A_s, A_e, B_e, B_s даёт ту же нормаль, что и у четырёхугольника.
  return normal.LengthSq() > 1e-12f ? normal.Normalized() : (load(c[3]) - load(c[0])).Cross(load(c[2]) - load(c[1])).Normalized();
}

float hull_grid::area(const tile which) const {
  const auto k = corners(which);
  return (k[2] - k[0]).Cross(k[3] - k[1]).Length() / 2;
}

uint32_t hull_grid::chunk(const tile which) const {
  const auto [si, r, c] = place(which);
  const auto& s = strips[si];
  return s.first_chunk + (r / chunk_side) * s.chunk_columns + c / chunk_side;
}

void hull_grid::neighbours(const tile which, std::vector<tile>& out) const {
  out.clear();
  const auto [si, r, c] = place(which);
  const auto& s = strips[si];
  const auto& row = rows[s.first_row + r];
  const uint64_t n = row.cells;
  if (c > 0) out.push_back(tile(row.first_cell + c - 1));
  if (c + 1 < n) out.push_back(tile(row.first_cell + c + 1));
  // Ряды делят общий рельс; ячейки соседствуют, если их доли рельса перекрываются не в точке.
  for (const int dr : {-1, 1}) {
    if ((dr < 0 && r == 0) || (dr > 0 && r + 1 >= s.rows)) continue;
    const auto& other = rows[s.first_row + r + uint32_t(dr)];
    const uint64_t m = other.cells;
    const uint64_t first = (uint64_t(c) * m) / n;
    for (uint64_t k = first; k < m; ++k) {
      if (k * n >= (uint64_t(c) + 1) * m) break;
      if (uint64_t(c) * m < (k + 1) * n) out.push_back(tile(other.first_cell + uint32_t(k)));
    }
  }
  const auto range = std::ranges::equal_range(seams, which, {}, &std::pair<tile, tile>::first);
  for (const auto& [self, other] : range) {
    out.push_back(other);
  }
}

void hull_grid::chunk_cells(const uint32_t chunk, std::vector<tile>& out) const {
  out.clear();
  const auto it = std::ranges::upper_bound(strips, chunk, {}, &plate_strip::first_chunk) - 1;
  const auto& s = *it;
  const uint32_t local = chunk - s.first_chunk;
  const uint32_t block_row = local / s.chunk_columns, block_column = local % s.chunk_columns;
  for (uint32_t r = block_row * chunk_side; r < std::min(s.rows, (block_row + 1) * chunk_side); ++r) {
    const auto& row = rows[s.first_row + r];
    for (uint32_t c = block_column * chunk_side; c < std::min<uint32_t>(row.cells, (block_column + 1) * chunk_side); ++c) {
      out.push_back(tile(row.first_cell + c));
    }
  }
}

size_t hull_grid::bytes() const {
  size_t names = 0;
  for (const auto& s : strips) {
    names += s.name.capacity() > 15 ? s.name.capacity() + 1 : 0;
  }
  return strips.size() * sizeof(plate_strip) + names + rows.size() * sizeof(plate_row) + seams.size() * sizeof(seams[0]);
}

hull_grid build_plating(const std::span<const triangle> skin, const std::span<const compartment> rooms,
                        const std::span<const plating_cutout> cutouts, const float step, const std::string_view source) {
  return builder(skin, rooms, cutouts, step, source).build();
}

}
