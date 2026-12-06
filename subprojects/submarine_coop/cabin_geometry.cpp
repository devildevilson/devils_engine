#include "cabin_geometry.h"

#include <cmath>
#include <string>

#include "devils_engine/bindings/data_conversion.h"
#include "devils_engine/utils/error.h"

namespace submarine_coop::interior {
namespace {

using devils_engine::utils::error;

struct fixture_document {
  std::array<float, 3> centre;
  std::array<float, 3> half;
  uint32_t paint;
  std::optional<bool> ceiling;
};

struct airlock_document {
  float x;
  float seam;
  float half_width;
  float transfer;
  fixture_document shutter;
  fixture_document handle;
  std::vector<fixture_document> flange;
  fixture_document approach_floor;
  fixture_document station_floor;
  std::vector<fixture_document> station_frame;
};

struct room_document {
  std::vector<fixture_document> fixtures;
  std::vector<fixture_document> lamps;
  std::vector<fixture_document> trim;
  std::vector<fixture_document> seams;
  airlock_document airlock;
};

struct fault_document {
  std::string module;
  uint32_t paint;
  std::optional<std::array<float, 4>> block;
};

struct part_document {
  std::optional<std::array<float, 4>> block;
  std::optional<std::array<float, 2>> pin;
  std::optional<std::vector<std::array<float, 2>>> wire;
  float depth;
  std::optional<float> thickness;
  std::optional<float> radius;
  uint32_t paint;
  std::optional<fault_document> fault;
};

struct equipment_document {
  std::vector<part_document> breaker;
  std::vector<part_document> optics;
};

template <typename T>
struct installed {
  std::string text;
  T value;
};
std::optional<installed<room_shape>> room;
std::optional<installed<equipment_shape>> equipment;

bool finite(const std::array<float, 3>& v) { return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]); }

// ceiling (hidden in the overview) only belongs to the fixtures; elsewhere the field would be read by nobody.
fixture fixture_of(const fixture_document& doc, const std::string_view source, const std::string& what,
                   const bool ceiling_allowed = false) {
  if (doc.ceiling && !ceiling_allowed) error{}("{}: {} sets ceiling, which only fixtures have", source, what);
  if (!finite(doc.centre) || !finite(doc.half) || !(doc.half[0] > 0 && doc.half[1] > 0 && doc.half[2] > 0))
    error{}("{}: {} needs a finite centre and positive half sizes, got half ({}, {}, {})", source, what, doc.half[0],
            doc.half[1], doc.half[2]);
  if (doc.paint > 0xffffff) error{}("{}: {} paint {:#x} is not 0xRRGGBB", source, what, doc.paint);
  return {{doc.centre[0], doc.centre[1], doc.centre[2]}, {doc.half[0], doc.half[1], doc.half[2]}, doc.paint,
          doc.ceiling.value_or(false)};
}

std::vector<fixture> list_of(const std::vector<fixture_document>& docs, const std::string_view source, const std::string_view name,
                             const bool ceiling_allowed = false) {
  std::vector<fixture> result;
  for (size_t i = 0; i < docs.size(); ++i)
    result.push_back(fixture_of(docs[i], source, std::format("{} {}", name, i + 1), ceiling_allowed));
  return result;
}

template <size_t N>
std::array<fixture, N> array_of(const std::vector<fixture_document>& docs, const std::string_view source,
                                const std::string_view name) {
  if (docs.size() != N) error{}("{}: airlock {} has {} boxes instead of {}", source, name, docs.size(), N);
  std::array<fixture, N> result;
  for (size_t i = 0; i < N; ++i) result[i] = fixture_of(docs[i], source, std::format("airlock {} {}", name, i + 1));
  return result;
}

room_shape parse_room(const std::string_view text, const std::string_view source) {
  sol::state lua;
  const auto doc = devils_engine::bindings::from_lua<room_document>(devils_engine::bindings::tavl_to_lua(lua, text));
  room_shape result;
  result.fixtures = list_of(doc.fixtures, source, "fixture", true);
  result.lamps = list_of(doc.lamps, source, "lamp");
  result.trim = list_of(doc.trim, source, "trim");
  result.seams = list_of(doc.seams, source, "seam");
  if (result.fixtures.empty()) error{}("{}: the cabin has no fixtures", source);
  const auto& air = doc.airlock;
  if (!std::isfinite(air.x) || !std::isfinite(air.seam) || !(air.half_width > 0) || !(air.transfer > 0))
    error{}("{}: airlock x {} and seam {} must be finite, half_width {} and transfer {} positive", source, air.x, air.seam,
            air.half_width, air.transfer);
  auto& shape = result.airlock;
  shape.x = air.x;
  shape.seam = air.seam;
  shape.half_width = air.half_width;
  shape.transfer = air.transfer;
  shape.shutter = fixture_of(air.shutter, source, "airlock shutter");
  shape.handle = fixture_of(air.handle, source, "airlock handle");
  shape.approach_floor = fixture_of(air.approach_floor, source, "airlock approach_floor");
  shape.station_floor = fixture_of(air.station_floor, source, "airlock station_floor");
  shape.flange = array_of<4>(air.flange, source, "flange");
  shape.station_frame = array_of<3>(air.station_frame, source, "station_frame");
  return result;
}

int32_t module_of(const std::string_view name) {
  if (name == "switch") return 0;
  if (name == "relay") return 1;
  if (name == "terminal") return 2;
  return -1;
}

rect rect_of(const std::array<float, 4>& v, const std::string_view source, const std::string& what) {
  const rect r{v[0], v[1], v[2], v[3]};
  if (!(r.w > 0 && r.h > 0 && std::isfinite(r.x) && std::isfinite(r.y)))
    error{}("{}: {} block ({}, {}, {}, {}) needs a positive size", source, what, r.x, r.y, r.w, r.h);
  return r;
}

std::vector<equipment_part> parts_of(const std::vector<part_document>& docs, const std::string_view source,
                                     const std::string_view post, const bool faults) {
  std::vector<equipment_part> result;
  for (size_t i = 0; i < docs.size(); ++i) {
    const auto& doc = docs[i];
    const auto what = std::format("{} part {}", post, i + 1);
    if (int(doc.block.has_value()) + int(doc.pin.has_value()) + int(doc.wire.has_value()) != 1)
      error{}("{}: {} must be exactly one of block, pin and wire", source, what);
    if (doc.paint > 0xffffff) error{}("{}: {} paint {:#x} is not 0xRRGGBB", source, what, doc.paint);
    equipment_part part;
    part.depth = doc.depth;
    part.paint = doc.paint;
    if (doc.block || doc.pin) {
      if (!doc.thickness || !(*doc.thickness > 0)) error{}("{}: {} needs a positive thickness", source, what);
      part.thickness = *doc.thickness;
    } else if (doc.thickness) {
      error{}("{}: {} is a wire, which has no thickness", source, what);
    }
    if (doc.radius && !doc.pin) error{}("{}: {} sets radius, which only a pin has", source, what);
    if (doc.block) {
      part.kind = part_kind::block;
      part.area = rect_of(*doc.block, source, what);
    } else if (doc.pin) {
      part.kind = part_kind::pin;
      part.point = {(*doc.pin)[0], (*doc.pin)[1]};
      if (!doc.radius || !(*doc.radius > 0)) error{}("{}: {} needs a positive radius", source, what);
      part.radius = *doc.radius;
    } else {
      part.kind = part_kind::wire;
      if (doc.wire->size() < 2) error{}("{}: {} wire needs at least two points", source, what);
      for (const auto& p : *doc.wire) part.path.push_back({p[0], p[1]});
    }
    if (doc.fault) {
      if (!faults) error{}("{}: {} has a fault, but only breaker modules fail", source, what);
      part.fault_module = module_of(doc.fault->module);
      if (part.fault_module < 0)
        error{}("{}: {} fault module '{}' is not switch, relay or terminal", source, what, doc.fault->module);
      if (doc.fault->paint > 0xffffff) error{}("{}: {} fault paint {:#x} is not 0xRRGGBB", source, what, doc.fault->paint);
      part.fault_paint = doc.fault->paint;
      if (doc.fault->block) {
        if (part.kind != part_kind::block) error{}("{}: {} moves on a fault, but only a block can", source, what);
        part.fault_area = rect_of(*doc.fault->block, source, what + " fault");
      }
    }
    result.push_back(std::move(part));
  }
  return result;
}

equipment_shape parse_equipment(const std::string_view text, const std::string_view source) {
  sol::state lua;
  const auto doc = devils_engine::bindings::from_lua<equipment_document>(devils_engine::bindings::tavl_to_lua(lua, text));
  return {parts_of(doc.breaker, source, "breaker", true), parts_of(doc.optics, source, "optics", false)};
}

template <typename T, typename Parse>
const T& install(std::optional<installed<T>>& slot, const std::string_view tavl, const std::string_view source,
                 const Parse& parse) {
  if (slot) {
    if (slot->text != tavl) error{}("{}: a different document is already installed in this process", source);
    return slot->value;
  }
  slot = installed<T>{std::string(tavl), parse(tavl, source)};
  return slot->value;
}

}

const room_shape& load_room(const std::string_view tavl, const std::string_view source) {
  return install(room, tavl, source, parse_room);
}

const equipment_shape& load_equipment(const std::string_view tavl, const std::string_view source) {
  return install(equipment, tavl, source, parse_equipment);
}

const room_shape& room_geometry() {
  if (!room) error{}("submarine_coop interior: the cabin room is not loaded (load_room)");
  return room->value;
}

const equipment_shape& equipment_geometry() {
  if (!equipment) error{}("submarine_coop interior: the cabin equipment is not loaded (load_equipment)");
  return equipment->value;
}

}
