#include "cabin_geometry.h"

#include <cmath>
#include <string>

#include "devils_engine/bindings/data_conversion.h"
#include "devils_engine/utils/error.h"

namespace submarine_coop::interior {
namespace {

using devils_engine::utils::error;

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
std::optional<installed<equipment_shape>> equipment;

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

const equipment_shape& load_equipment(const std::string_view tavl, const std::string_view source) {
  return install(equipment, tavl, source, parse_equipment);
}

const equipment_shape& equipment_geometry() {
  if (!equipment) error{}("submarine_coop interior: the cabin equipment is not loaded (load_equipment)");
  return equipment->value;
}

}
