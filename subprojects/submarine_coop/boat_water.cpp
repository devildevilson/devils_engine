#include "boat_water.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <unordered_map>

#include "devils_engine/utils/error.h"

namespace submarine_coop::boat {
namespace {

using devils_engine::utils::error;

constexpr float pi = std::numbers::pi_v<float>;
// Течь старой вставки без отверстия по ступени повреждения, м³/с.
constexpr std::array leak_rate{0.0f, .20f, .60f, 1.55f};
// Трещина — щель такой ширины вдоль ячейки.
constexpr float crack_width = .002f;
// Мёртвая зона напора 0,5 мм: напор залитого отсека — средневзвешенное около сотни метров, и округление float иначе даёт
// вечный ручеёк.
constexpr float head_dead_band = .0005f;
// Дверь шлюза: «сухо» и «заполнено» с таким допуском уровня, м.
constexpr float seal_tolerance = .05f;
// Струя толкает тело не быстрее этого; вода тормозит погружённое тело с такой постоянной, 1/с.
constexpr float body_jet_limit = 12.0f;
constexpr float submerged_drag = 1.5f;
// Струя расширяется конусом: тангенс полуугла около 11°, как у затопленной турбулентной струи.
constexpr float jet_spread = .2f;
constexpr float jet_reach_limit = 20.0f;
// Сечение струи для доли, которую перекрывает тело: столько равных по площади точек диска.
constexpr int jet_samples = 64;
// Устье струи — чуть внутри стороны, куда она бьёт, чтобы луч не упёрся в края самого отверстия.
constexpr float mouth_clearance = .03f;

bool room_of(const boat_layout& layout, const region where) { return size_t(where) < layout.compartments.size(); }

// Проём между отсеками или наружу, через который может идти вода.
bool flows(const boat_layout& layout, const doorway& door) {
  const auto side = [&](const region r) { return r == region::outside || room_of(layout, r); };
  return door.a != door.b && side(door.a) && side(door.b);
}

}

std::optional<std::pair<Vec3, float>> suction(const jet& stream, const Vec3 point, const float pad) {
  const auto rel = point - stream.mouth;
  if (rel.Dot(stream.axis) >= -.02f) return std::nullopt;
  const float distance = rel.Length();
  if (distance > 4 * stream.radius + .3f + pad) return std::nullopt;
  const float near = std::min(1.0f, (stream.radius + pad) / std::max(distance, 1e-3f));
  return std::pair{(stream.mouth + stream.axis * .1f - point).Normalized(), stream.speed * near * near};
}

Vec3 closest_on_segment(const Vec3 a, const Vec3 b, const Vec3 point) {
  const auto line = b - a;
  const float length = line.LengthSq();
  const float t = length > 1e-12f ? std::clamp((point - a).Dot(line) / length, 0.0f, 1.0f) : 0.0f;
  return a + line * t;
}

std::optional<jet_contact> contact(const jet& stream, const Vec3 a, const Vec3 b, const float radius) {
  if (stream.spray || stream.flow <= 0) return std::nullopt;
  const float xa = (a - stream.mouth).Dot(stream.axis), xb = (b - stream.mouth).Dot(stream.axis);
  if (std::max(xa, xb) + radius < -.02f) return std::nullopt;
  const float along = std::max(0.0f, std::min(xa, xb) - radius);
  if (along > stream.length) return std::nullopt;
  const float width = stream.width(along);
  const auto centre = stream.centre(along);
  const auto e1 = stream.axis.GetNormalizedPerpendicular(), e2 = stream.axis.Cross(e1);
  const auto flat = [&](const Vec3 p) { return p - stream.axis * (p - centre).Dot(stream.axis); };
  const auto pa = flat(a), pb = flat(b);
  int covered = 0;
  for (int k = 0; k < jet_samples; ++k) {
    // Подсолнух: точки диска равной площади.
    const float r = width * std::sqrt((float(k) + .5f) / jet_samples), angle = 2.39996323f * float(k);
    const auto q = centre + (e1 * std::cos(angle) + e2 * std::sin(angle)) * r;
    if ((closest_on_segment(pa, pb, q) - q).LengthSq() <= radius * radius) ++covered;
  }
  if (covered == 0) return std::nullopt;
  return jet_contact{float(covered) / jet_samples, along};
}

// Средняя скорость воды в сечении конуса: поток импульса ρ·π·b²·u² сохраняется.
float mean_speed(const jet& stream, const float along) {
  const float width = stream.width(along);
  return std::min(stream.speed, std::sqrt(stream.momentum(along) / (water_density * pi * width * width)));
}

float jet::momentum(const float along) const {
  const float damp = fade > 0 && wet > 0 ? std::exp(-std::clamp(along, 0.0f, wet) / fade) : 1.0f;
  return water_density * flow * speed * damp;
}

float jet::width(const float along) const { return radius + jet_spread * std::max(0.0f, along); }

// В воздухе струя падает: за время пути along / speed середина опускается на g·t²/2, но не ниже пола, по которому вода
// растекается.
Vec3 jet::centre(const float along) const {
  auto point = mouth + axis * along;
  if (!ballistic || speed <= 1e-3f) return point;
  const float time = std::max(0.0f, along) / speed;
  point.SetY(std::max(point.GetY() - .5f * gravity_acceleration * time * time, std::min(point.GetY(), floor + std::min(width(along), .3f))));
  return point;
}

float pressure_limit(const boat_layout& layout, const crew_pressure& crew) {
  if (!crew.suit) return layout.bare_limit;
  if (*crew.suit >= layout.suits.size())
    error{}("submarine_coop boat '{}': the crew member wears suit {} of {}", layout.name, *crew.suit, layout.suits.size());
  return layout.suits[*crew.suit].limit;
}

water_model::water_model(const boat_layout& layout)
  : layout_(layout), levels_(layout.compartments.size()), fullness_(layout.compartments.size()), goals_(layout.compartments.size()),
    heads_(layout.compartments.size()), filled_(layout.compartments.size()), door_flows_(layout.passages.size()),
    patch_flows_(layout.patches.size()) {}

void water_model::start(const water_view& view) const {
  view.water.volume.assign(layout_.compartments.size(), 0.0f);
  view.memory = {};
  view.controls = {};
}

region water_model::where(const Vec3 point) const {
  const auto room = layout_.locate(point);
  return room == region::outside && pocket_ && pocket_->contains(point) ? pocket_room_ : room;
}

void water_model::join(const std::optional<bounds> space, const region room) {
  if (space && !room_of(layout_, room))
    error{}("submarine_coop boat '{}': a dry space joined to {}, not a compartment", layout_.name, int(room));
  pocket_ = space;
  pocket_room_ = space ? room : region::outside;
}

float water_model::level(const region where) const {
  if (where == region::outside) return sea_;
  return room_of(layout_, where) ? levels_[size_t(where)] : 0.0f;
}

float water_model::head(const region where) const { return surface_of(where); }

float water_model::surface_of(const region side) const {
  if (side == region::outside) return sea_;
  return room_of(layout_, side) ? heads_[size_t(side)] : -std::numeric_limits<float>::max();
}

float water_model::pressure(const region where, const float y) const {
  if (where != region::outside && !room_of(layout_, where)) return 0;
  return water_density * gravity_acceleration * std::max(0.0f, surface_of(where) - y);
}

bool water_model::submerged(const Vec3 point) const {
  const auto room = where(point);
  if (room == region::outside) return point.GetY() < sea_;
  if (!room_of(layout_, room)) return false;
  return point.GetY() < layout_.compartments[size_t(room)].floor + levels_[size_t(room)];
}

float water_model::surface_at(const Vec3 point) const {
  const auto room = where(point);
  if (room == region::outside) return sea_;
  return room_of(layout_, room) ? layout_.compartments[size_t(room)].floor + levels_[size_t(room)] : point.GetY();
}

float water_model::fullness(const region where) const { return room_of(layout_, where) ? fullness_[size_t(where)] : 1.0f; }

float water_model::fill_goal(const region chamber) const {
  const auto& room = layout_.compartments[size_t(chamber)];
  return std::clamp(sea_ - room.floor, 0.0f, room.top - room.floor);
}

float water_model::door_flow(const passage which) const { return door_flows_.at(size_t(which)); }

lock_conditions water_model::lock(const water_controls& controls, const bool docked) const {
  return {docked, controls.fill, levels_, goals_, seal_tolerance};
}

float water_model::full(const size_t room) const {
  const auto& area = layout_.compartments[room];
  return area.volume_at(area.top - area.floor);
}

void water_model::collect_leaks(const hull_view& view) {
  if (leaks_known_ && leak_plating_ == view.plating.cells) return;
  leaks_known_ = true;
  leak_plating_ = view.plating.cells;
  leaks_.clear();
  const auto& grid = layout_.plating;
  constexpr auto unseen = std::numeric_limits<uint32_t>::max();
  std::vector<uint32_t> leak_of(grid.size(), unseen);
  std::vector<tile> queue, around;
  for (size_t i = 0; i < grid.size(); ++i) {
    const auto start = tile(i);
    const auto kind = cell_state(view.plating, start);
    if ((kind != plating::holed && kind != plating::cracked) || leak_of[i] != unseen) continue;
    const auto& strip = grid.strip(start);
    hull_leak entry{{}, strip.inner, strip.outer, kind == plating::cracked, 0, 1e9f, -1e9f, Vec3::sZero(), Vec3::sZero()};
    const auto index = uint32_t(leaks_.size());
    leak_of[i] = index;
    queue.assign(1, start);
    while (!queue.empty()) {
      const auto cell = queue.back();
      queue.pop_back();
      entry.cells.push_back(cell);
      grid.neighbours(cell, around);
      for (const auto other : around) {
        if (cell_state(view.plating, other) != kind || leak_of[size_t(other)] != unseen) continue;
        const auto& side = grid.strip(other);
        if (side.inner != entry.inner || side.outer != entry.outer) continue;
        leak_of[size_t(other)] = index;
        queue.push_back(other);
      }
    }
    for (const auto cell : entry.cells) {
      const float area = grid.area(cell);
      const float open = entry.crack ? crack_width * std::sqrt(area) : area;
      entry.area += open;
      entry.centre += grid.centre(cell) * open;
      entry.normal += grid.outward(cell) * area;
      for (const auto p : grid.corners(cell)) {
        entry.low = std::min(entry.low, p.GetY());
        entry.high = std::max(entry.high, p.GetY());
      }
    }
    entry.centre /= entry.area;
    entry.normal = entry.normal.NormalizedOr(grid.outward(entry.cells.front()));
    leaks_.push_back(std::move(entry));
  }
}

// Напор: у отсека со свободной поверхностью — её высота. Залитый целиком отсек несжимаем: его давление задают открытые
// соединения, как у последовательных отверстий — H = Σ A²·H_j / Σ A² (равные расходы Q ~ A·√ΔH), но не ниже потолка:
// ниже вода уходит и появляется свободная поверхность. Без открытых соединений напор — потолок.
void water_model::compute_heads(const hull_view& view, const water_view& water) {
  const size_t count = layout_.compartments.size();
  const auto& volume = water.water.volume;
  for (size_t i = 0; i < count; ++i) {
    const auto& room = layout_.compartments[i];
    heads_[i] = room.floor + levels_[i];
    filled_[i] = volume[i] >= full(i) - 1e-3f;
    if (filled_[i]) heads_[i] = room.top;
  }
  if (std::ranges::none_of(filled_, [](const uint8_t f) { return f != 0; })) return;
  struct link {
    region a, b;
    float weight;
  };
  std::vector<link> links;
  for (const auto& entry : leaks_) links.push_back({entry.inner, entry.outer, entry.area * entry.area});
  for (size_t i = 0; i < layout_.patches.size(); ++i) {
    if (const auto& aperture = layout_.patches[i].aperture) {
      const auto& open = aperture->stages[view.patches.stages[i]];
      const float area = open.width * open.height;
      if (area > 0) links.push_back({layout_.patches[i].owner, region::outside, area * area});
    }
  }
  for (size_t i = 0; i < layout_.passages.size(); ++i) {
    const auto& door = layout_.passages[i];
    if (view.openings.open[i] && flows(layout_, door)) links.push_back({door.a, door.b, door.area() * door.area()});
  }
  // Точное решение: для залитых отсеков Σ w·(H_i − H_j) = 0, известны море и отсеки со свободной поверхностью. Отсек, чей
  // напор вышел ниже потолка, закрепляется на потолке, и система решается заново. Слабая привязка к потолку делает
  // однозначной группу залитых отсеков без выхода наружу: её напор — потолок.
  std::vector<int> unknown(count, -1);
  std::vector<size_t> rooms;
  for (size_t i = 0; i < count; ++i) {
    if (filled_[i]) rooms.push_back(i);
  }
  float largest = 0;
  for (const auto& l : links) largest = std::max(largest, l.weight);
  const double anchor = 1e-9 * std::max(double(largest), 1e-12);
  for (size_t round = 0; round <= rooms.size() && !rooms.empty(); ++round) {
    const size_t n = rooms.size();
    std::ranges::fill(unknown, -1);
    for (size_t k = 0; k < n; ++k) unknown[rooms[k]] = int(k);
    std::vector<double> matrix(n * n, 0.0), rhs(n, 0.0);
    for (size_t k = 0; k < n; ++k) {
      matrix[k * n + k] = anchor;
      rhs[k] = anchor * layout_.compartments[rooms[k]].top;
    }
    const auto known = [&](const region r) { return r == region::outside ? double(sea_) : double(heads_[size_t(r)]); };
    const auto add = [&](const region self, const region other, const double w) {
      if (!room_of(layout_, self) || unknown[size_t(self)] < 0 || self == other) return;
      if (other != region::outside && !room_of(layout_, other)) return;
      const auto k = size_t(unknown[size_t(self)]);
      matrix[k * n + k] += w;
      if (other != region::outside && unknown[size_t(other)] >= 0) matrix[k * n + size_t(unknown[size_t(other)])] -= w;
      else rhs[k] += w * known(other);
    };
    for (const auto& l : links) {
      add(l.a, l.b, l.weight);
      add(l.b, l.a, l.weight);
    }
    // Гаусс с выбором главного элемента: матрица диагонально преобладающая, но не всегда строго.
    for (size_t c = 0; c < n; ++c) {
      size_t pivot = c;
      for (size_t r = c + 1; r < n; ++r) {
        if (std::abs(matrix[r * n + c]) > std::abs(matrix[pivot * n + c])) pivot = r;
      }
      if (pivot != c) {
        for (size_t j = 0; j < n; ++j) std::swap(matrix[c * n + j], matrix[pivot * n + j]);
        std::swap(rhs[c], rhs[pivot]);
      }
      for (size_t r = c + 1; r < n; ++r) {
        const double f = matrix[r * n + c] / matrix[c * n + c];
        if (f == 0) continue;
        for (size_t j = c; j < n; ++j) matrix[r * n + j] -= f * matrix[c * n + j];
        rhs[r] -= f * rhs[c];
      }
    }
    std::vector<double> solved(n);
    for (size_t c = n; c-- > 0;) {
      double sum = rhs[c];
      for (size_t j = c + 1; j < n; ++j) sum -= matrix[c * n + j] * solved[j];
      solved[c] = sum / matrix[c * n + c];
    }
    std::vector<size_t> next;
    for (size_t k = 0; k < n; ++k) {
      const float top = layout_.compartments[rooms[k]].top;
      heads_[rooms[k]] = std::max(top, float(solved[k]));
      if (solved[k] >= top) next.push_back(rooms[k]);
    }
    if (next.size() == n) break;
    rooms = std::move(next);
  }
}

// Направление внутрь стороны `a` через проём вдоль его нормали.
Vec3 water_model::into_a(const doorway& door) const {
  auto normal = Vec3::sZero();
  normal.SetComponent(uint32_t(door.normal), 1);
  const auto middle = [&](const compartment& room) {
    return Vec3((room.x_min + room.x_max) / 2, (room.floor + room.top) / 2, (room.z_min + room.z_max) / 2);
  };
  float side = 0;
  if (room_of(layout_, door.a)) side = (middle(layout_.compartments[size_t(door.a)]) - door.centre).Dot(normal);
  else if (room_of(layout_, door.b)) side = -(middle(layout_.compartments[size_t(door.b)]) - door.centre).Dot(normal);
  return side < 0 ? -normal : normal;
}

// Расход через отверстие по разности напоров сторон: Q = Cd·A·√(2g·|Δh|). Напор стороны — глубина под её поверхностью
// воды в середине смоченной части. Воздух воду не держит. Положительный расход — в сторону `inner`.
water_model::orifice_flow water_model::orifice(const region inner, const region outer, const float area, const float low,
                                               const float high) const {
  const float inside = surface_of(inner), outside = surface_of(outer);
  const float top = std::max(inside, outside);
  if (area <= 0 || top <= low) return {};
  const float wet = high > low ? std::clamp((top - low) / (high - low), 0.0f, 1.0f) : 1.0f;
  const float middle = (low + std::min(high, top)) / 2;
  const float head = std::max(0.0f, outside - middle) - std::max(0.0f, inside - middle);
  if (std::abs(head) < head_dead_band) return {};
  const float speed = layout_.discharge * std::sqrt(2 * gravity_acceleration * std::abs(head));
  return {std::copysign(area * wet * speed, head), speed, middle, wet};
}

// Сколько можно перелить за шаг, не перескочив выравнивание уровней.
float water_model::equalize(const compartment_water& water, const region from, const region to) const {
  // У залитого целиком отсека напор задают соединения, а объём ограничивает масштаб «принять не больше свободного и
  // отданного»: выравнивание уровней к нему не относится.
  const auto pressed = [&](const region r) { return r != region::outside && filled_[size_t(r)]; };
  if (pressed(from) || pressed(to)) return std::numeric_limits<float>::max();
  const auto settle = [&](const size_t room, const float level) {
    const auto& area = layout_.compartments[room];
    return area.volume_at(std::clamp(level - area.floor, 0.0f, area.top - area.floor));
  };
  if (to == region::outside) return water.volume[size_t(from)] - settle(size_t(from), sea_);
  if (from == region::outside) return settle(size_t(to), sea_) - water.volume[size_t(to)];
  const float drop = surface_of(from) - surface_of(to);
  const auto& a = layout_.compartments[size_t(from)];
  const auto& b = layout_.compartments[size_t(to)];
  return std::max(0.0f, drop / (1 / a.area() + 1 / b.area()));
}

// Свободный путь струи до первой преграды (обшивка, переборка, палуба; лист настила и кожух струя проходит) и падает ли
// она: в воздухе середина струи опускается, в воде — нет.
void water_model::trace(jet& stream, const hull_bodies& hull) const {
  const auto start = stream.mouth + stream.axis * mouth_clearance;
  stream.ballistic = !submerged(start);
  const auto room = where(start);
  const bool inside = room_of(layout_, room);
  stream.floor = inside ? layout_.compartments[size_t(room)].floor : -1e9f;
  const float surface = room == region::outside ? sea_ : inside ? stream.floor + levels_[size_t(room)] : -1e9f;
  stream.length = mouth_clearance + hull.free_path(start, stream.axis, jet_reach_limit);
  // Затопленная струя — над ней воды больше двух её радиусов — идёт до преграды, но вода отсека гасит её: на пути `wet`
  // под водой поток импульса падает в e раз на `jet_fade_m`. Вышедшая из воды вверх поднимается фонтаном на остаток
  // скорости, v²/2g. Струя в воздухе или в мелком слое падает на пол и растекается тонким слоем во все стороны: дальше
  // точки падения она толкает ещё столько же и полметра, потом слой уже не держит импульса. Струя вверх в воздухе
  // поднимается на v²/2g.
  stream.fade = layout_.handling.jet_fade_m;
  stream.wet = 0;
  if (surface > stream.mouth.GetY() + 2 * stream.radius) {
    const float rise = stream.axis.GetY();
    stream.wet = rise > 1e-3f ? std::min(stream.length, (surface - stream.mouth.GetY()) / rise) : stream.length;
    if (rise > .7f && stream.wet < stream.length) {
      const float left = stream.speed * std::exp(-stream.wet / stream.fade);
      stream.length = std::min(stream.length, stream.wet + left * left / (2 * gravity_acceleration) + .3f);
    }
    return;
  }
  if (stream.axis.GetY() > .7f) {
    if (stream.ballistic) stream.length = std::min(stream.length, stream.speed * stream.speed / (2 * gravity_acceleration) + .3f);
    return;
  }
  if (stream.axis.GetY() < -.7f) return;
  const float fall = std::max(0.0f, stream.mouth.GetY() - stream.floor);
  const float horizontal = std::sqrt(std::max(0.0f, 1 - stream.axis.GetY() * stream.axis.GetY()));
  const float landing = stream.speed * horizontal * std::sqrt(2 * fall / gravity_acceleration);
  stream.length = std::min(stream.length, 2 * landing + .5f);
}

// Струя снизу срывает лежащий лист настила, если поток импульса ρ·Q·v больше его удержания.
bool water_model::tear_sheets(const hull_view& view, hull_bodies& hull) const {
  bool torn = false;
  for (size_t i = 0; i < layout_.panels.size(); ++i) {
    if (view.sheets.state[i] != panel_state::laid) continue;
    const auto& sheet = layout_.panels[i];
    const float level = sheet.contour.front().GetY();
    for (const auto& stream : jets_) {
      if (stream.spray || stream.axis.GetY() < .5f || stream.mouth.GetY() > level) continue;
      const auto rise = (level - stream.mouth.GetY()) / stream.axis.GetY();
      if (rise > stream.length || !sheet.covers(stream.mouth + stream.axis * rise)) continue;
      if (stream.momentum(rise) <= sheet.hold) continue;
      hull.tear_sheet(view, i);
      torn = true;
      break;
    }
  }
  return torn;
}

bool water_model::advance(const hull_view& view, const water_view& state, hull_bodies& hull, const float sea_level,
                          const bool pump_fed) {
  auto& volume = state.water.volume;
  const size_t rooms = layout_.compartments.size();
  if (volume.size() != rooms)
    error{}("submarine_coop boat '{}': water of {} compartments for {} in the set", layout_.name, volume.size(), rooms);
  sea_ = sea_level;
  for (size_t i = 0; i < rooms; ++i) levels_[i] = layout_.compartments[i].depth_at(volume[i]);
  collect_leaks(view);
  compute_heads(view, state);
  jets_.clear();
  struct transfer {
    region from, to;
    float volume, sign;
    float* record;
    jet stream;
  };
  std::vector<transfer> moves;
  std::vector<float> leaving(rooms), arriving(rooms);

  // Возраст напора: с появления источника или его роста больше чем на десятую площади. Части разделённой течи наследуют
  // один ключ: возраст растёт раз за тик.
  const auto& known = state.memory.sources;
  std::vector<water_source> sources;
  std::unordered_map<uint64_t, size_t> seen;
  const auto age_of = [&](const uint64_t key, const float area) {
    if (const auto found = seen.find(key); found != seen.end()) {
      auto& mark = sources[found->second];
      if (area > mark.area * 1.1f) mark = {key, area, 0};
      mark.area = std::max(mark.area, area);
      return mark.age;
    }
    water_source mark{key, area, 0};
    const auto old = std::ranges::lower_bound(known, key, {}, &water_source::key);
    if (old != known.end() && old->key == key) {
      mark = *old;
      if (area > mark.area * 1.1f) mark = {key, area, 0};
      else mark.age += tick_seconds;
      mark.area = std::max(mark.area, area);
    }
    seen.emplace(key, sources.size());
    sources.push_back(mark);
    return mark.age;
  };
  // Течь узнаётся по ячейкам прошлого тика: заваренный край или разделение не делают её новой.
  const auto& cells = state.memory.cells;
  const auto identity = [&](const hull_leak& entry) {
    auto key = uint32_t(std::ranges::min(entry.cells));
    std::optional<uint32_t> found;
    for (const auto cell : entry.cells) {
      const auto it = std::ranges::lower_bound(cells, uint32_t(cell), {}, &leak_cell::cell);
      if (it != cells.end() && it->cell == uint32_t(cell) && it->crack == entry.crack) found = std::min(found.value_or(it->key), it->key);
    }
    return found.value_or(key);
  };
  const auto plan = [&](const region inner, const region outer, const orifice_flow& f, const Vec3 mouth, const Vec3 inward,
                        const float area, const bool spray, float* record, const uint64_t key) {
    *record = 0;
    const float age = age_of(key, area);
    if (f.flow == 0) return;
    const region from = f.flow > 0 ? outer : inner, to = f.flow > 0 ? inner : outer;
    const float amount = std::min(std::abs(f.flow) * tick_seconds, equalize(state.water, from, to));
    if (amount <= 0) return;
    if (from != region::outside) leaving[size_t(from)] += amount;
    if (to != region::outside) arriving[size_t(to)] += amount;
    const float sign = f.flow > 0 ? 1.0f : -1.0f;
    jet stream{mouth, inward * sign, f.speed, .5f * std::sqrt(area * f.wet), 0, spray};
    stream.age = age;
    moves.push_back({from, to, amount, sign, record, stream});
  };
  // Старые вставки без отверстия текут постоянным расходом по ступени.
  for (size_t i = 0; i < layout_.patches.size(); ++i) {
    const auto& target = layout_.patches[i];
    const auto stage = view.patches.stages[i];
    if (const auto& aperture = target.aperture) {
      const auto& open = aperture->stages[stage];
      const auto centre = aperture->inset.centre;
      const float area = open.width * open.height;
      const auto f = orifice(target.owner, region::outside, area, centre.GetY() - open.height / 2, centre.GetY() + open.height / 2);
      plan(target.owner, region::outside, f, Vec3(centre.GetX(), f.middle, centre.GetZ()), Vec3(aperture->inward_x, 0, 0), area,
           false, &patch_flows_[i], (uint64_t(2) << 32) | i);
      continue;
    }
    const size_t room = size_t(target.owner);
    const auto& space = layout_.compartments[room];
    const auto capacity = space.volume_at(std::clamp(sea_ - space.floor, 0.0f, space.top - space.floor));
    patch_flows_[i] = leak_rate[stage];
    if (volume[room] < capacity) volume[room] = std::min(capacity, volume[room] + patch_flows_[i] * tick_seconds);
  }
  for (auto& entry : leaks_) {
    const auto f = orifice(entry.inner, entry.outer, entry.area, entry.low, entry.high);
    auto mouth = entry.centre;
    if (entry.high - entry.low > .05f) mouth.SetY(f.middle);
    plan(entry.inner, entry.outer, f, mouth, -entry.normal, entry.area, entry.crack, &entry.flow,
         (uint64_t(entry.crack ? 4 : 3) << 32) | identity(entry));
  }
  // Ячейки течей этого тика с их ключами: по ним следующий тик узнаёт ту же течь.
  std::vector<leak_cell> next_cells;
  for (const auto& entry : leaks_) {
    const auto key = identity(entry);
    for (const auto cell : entry.cells) next_cells.push_back({uint32_t(cell), key, entry.crack});
  }
  std::ranges::sort(next_cells, {}, &leak_cell::cell);
  // Открытый проём — отверстие размером с проём: тот же закон и та же струя. Закрытый держит воду.
  for (size_t i = 0; i < layout_.passages.size(); ++i) {
    door_flows_[i] = 0;
    const auto& door = layout_.passages[i];
    // Стыковочный люк открыт только при захвате дока: за ним сухой аванпост, воротник держит воду.
    if (!view.openings.open[i] || !flows(layout_, door) || door.require_dock) continue;
    const auto f = orifice(door.a, door.b, door.area(), door.sill(), door.lintel());
    auto mouth = door.centre;
    if (door.normal != axis::y) mouth.SetY(f.middle);
    plan(door.a, door.b, f, mouth, into_a(door), door.area(), false, &door_flows_[i], (uint64_t(1) << 32) | i);
  }
  std::ranges::sort(sources, {}, &water_source::key);
  state.memory.sources = std::move(sources);
  state.memory.cells = std::move(next_cells);
  // Отсек отдаёт не больше, чем в нём есть, и принимает не больше свободного объёма и того, что сам отдаёт: залитый
  // целиком отсек пропускает воду насквозь, но не копит.
  std::vector<std::pair<float, float>> scales(rooms, {1.0f, 1.0f});
  for (size_t i = 0; i < rooms; ++i) {
    auto& [give, take] = scales[i];
    if (leaving[i] > 0) give = std::clamp(volume[i] / leaving[i], 0.0f, 1.0f);
    if (arriving[i] > 0) take = std::clamp((full(i) - volume[i] + leaving[i] * give) / arriving[i], 0.0f, 1.0f);
  }
  for (auto& move : moves) {
    const float give = move.from == region::outside ? 1.0f : scales[size_t(move.from)].first;
    const float take = move.to == region::outside ? 1.0f : scales[size_t(move.to)].second;
    const float amount = move.volume * std::min(give, take);
    if (move.from != region::outside) volume[size_t(move.from)] -= amount;
    if (move.to != region::outside) volume[size_t(move.to)] += amount;
    *move.record = move.sign * amount / tick_seconds;
    if (amount <= 0) continue;
    move.stream.flow = amount / tick_seconds;
    if (!move.stream.spray) trace(move.stream, hull);
    jets_.push_back(move.stream);
  }
  for (auto& amount : volume) amount = std::max(0.0f, amount);
  if (layout_.pump && state.controls.pump && pump_fed) {
    auto& amount = volume[size_t(layout_.pump->source)];
    amount = std::max(0.0f, amount - layout_.pump->rate * tick_seconds);
  }
  const auto cycle = [&](const std::optional<lock_cycle>& lock, const bool fill) {
    if (!lock || view.openings.open[size_t(lock->inner)] || view.openings.open[size_t(lock->outer)]) return;
    const auto i = size_t(lock->chamber);
    const float goal = fill ? layout_.compartments[i].volume_at(fill_goal(lock->chamber)) : 0.0f;
    volume[i] += std::clamp(goal - volume[i], -lock->rate * tick_seconds, lock->rate * tick_seconds);
  };
  cycle(layout_.wet_lock, state.controls.fill);
  cycle(layout_.dock_lock, false);
  for (size_t i = 0; i < rooms; ++i) {
    volume[i] = std::min(volume[i], full(i));
    levels_[i] = layout_.compartments[i].depth_at(volume[i]);
    fullness_[i] = volume[i] / full(i);
    goals_[i] = fill_goal(region(i));
  }
  return tear_sheets(view, hull);
}

Vec3 water_model::push(const Vec3 point, const Vec3 velocity, const float pad, const float mass, const bool sinks,
                       const Vec3 gravity) const {
  auto change = Vec3::sZero();
  for (const auto& stream : jets_) {
    if (stream.spray) continue;
    // Струя разгоняет тело долей своего потока импульса до скорости воды в сечении.
    if (const auto touch = contact(stream, point, point, pad)) {
      const float goal = std::min(mean_speed(stream, touch->along), body_jet_limit) - velocity.Dot(stream.axis);
      if (goal > 0) change += stream.axis * std::min(goal, stream.momentum(touch->along) * touch->share / mass * tick_seconds);
      continue;
    }
    const auto field = suction(stream, point, pad);
    if (!field) continue;
    const auto [direction, speed] = *field;
    const float goal = std::min(speed, body_jet_limit) - velocity.Dot(direction);
    if (goal <= 0) continue;
    change += direction * std::min(goal, stream.momentum() / mass * tick_seconds);
  }
  if (submerged(point)) {
    change -= velocity * std::min(1.0f, submerged_drag * tick_seconds);
    // Мелкий предмет в воде нейтрально плавуч, как рыба или банка; ящик тонет.
    if (!sinks) change -= gravity * tick_seconds;
  }
  return change;
}

}
