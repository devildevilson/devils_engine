#include "devils_engine/utils/log.h"
#include <algorithm>

#include "devils_engine/aesthetics/serialization.h"

namespace devils_engine {
namespace aesthetics {
namespace serial {

namespace {
struct component_registry_storage {
  std::vector<component_registry::entry> table;
  bool frozen = false;
};

component_registry_storage& registry_storage() noexcept {
  static component_registry_storage value;
  return value;
}
} // namespace

const std::vector<component_registry::entry>& component_registry::table() noexcept {
  return registry_storage().table;
}

std::vector<component_registry::entry>& component_registry::mutable_table() noexcept {
  return registry_storage().table;
}

bool component_registry::frozen() noexcept {
  return registry_storage().frozen;
}

void component_registry::freeze() noexcept {
  registry_storage().frozen = true;
}

uint32_t component_registry::fingerprint() noexcept {
  // свёртка по УЖЕ отсортированной таблице -> детерминирована; считается один раз.
  freeze();
  static const uint32_t fp = [] {
    uint32_t acc = utils::serial::detail::fnv_offset;
    for (const auto& e : table()) {
      acc = (acc ^ e.hash) * utils::serial::detail::fnv_prime;
      acc = (acc ^ e.layout) * utils::serial::detail::fnv_prime;
    }
    return acc;
  }();
  return fp;
}

std::size_t estimate_size(const world* w) {
  component_registry::freeze();
  std::size_t total = 64 + w->removed_entity_ids().size() * sizeof(entityid_t);
  for (const auto& e : component_registry::table()) {
    total += 8 + e.est(w); // +8: hash+len блока
  }
  return total;
}

std::vector<std::byte> dump_world(const world* w) {
  std::vector<std::byte> buf;
  buf.reserve(estimate_size(w));
  writer wr{buf};
  dump_world(w, wr);
  return buf;
}

void dump_world(const world* w, writer& wr) {
  const auto& table = component_registry::table();
  const auto magic_pos = wr.pos();
  wr.u32(snapshot_magic);
  wr.u32(component_registry::fingerprint());

  wr.u64(uint64_t(w->index_capacity()));
  const auto removed = w->removed_entity_ids();
  wr.u64(uint64_t(removed.size()));
  for (const auto id : removed) {
    wr.u32(id);
  }

  uint32_t extra_count = 0;
  size_t extra_count_pos = 0;
  w->visit_versioned_slots([&](const entityid_t id, const bool retired) {
    if (!retired && std::ranges::any_of(table, [&](const auto& e) { return w->raw_has(id, e.type_id); })) return;
    if (extra_count == 0) {
      wr.patch_u32(magic_pos, snapshot_allocator_magic);
      extra_count_pos = wr.pos();
      wr.u32(0);
    }
    wr.u32(id);
    wr.u8(uint8_t(retired));
    ++extra_count;
  });
  if (extra_count != 0) wr.patch_u32(extra_count_pos, extra_count);

  wr.u32(uint32_t(table.size()));

  for (const auto& e : table) {
    wr.u32(e.hash);
    const std::size_t len_slot = wr.pos(); // резерв под byte_len
    wr.u32(0);
    const std::size_t body_start = wr.pos();

    e.dump(w, wr); // payload

    if (wr.pos() - body_start > UINT32_MAX) { wr.ok = false; return; }
    wr.patch_u32(len_slot, uint32_t(wr.pos() - body_start)); // бэкпатч длины
  }
}

std::optional<world> stage_world(reader& r) {
  world staged;
  const uint32_t magic = r.u32();
  const uint32_t fp = r.u32();
  // несовпадение -> восстановимо (чужой/старый/битый сейв): warn + false, не исключение.
  if (!r.ok || (magic != snapshot_magic && magic != snapshot_allocator_magic)) {
    utils::warn("bad snapshot magic: 0x{:08x} (expected 0x{:08x} or 0x{:08x})",
                magic, snapshot_magic, snapshot_allocator_magic);
    return std::nullopt;
  }
  if (fp != component_registry::fingerprint()) {
    utils::warn("snapshot schema mismatch: file 0x{:08x} vs build 0x{:08x}", fp, component_registry::fingerprint());
    return std::nullopt;
  }

  world::snapshot_state st;
  const auto index = r.u64();
  const uint64_t removed = r.u64();
  if (!r.good() || index > maximum_entities || removed > index ||
      removed > (r.size() - r.position()) / sizeof(entityid_t)) return std::nullopt;
  st.cur_index = std::size_t(index);
  st.removed_entities.reserve(std::size_t(removed));
  for (uint64_t i = 0; i < removed && r.ok; ++i) {
    st.removed_entities.push_back(r.u32());
  }
  if (!r.ok) {
    utils::warn("snapshot: truncated generator state");
    return std::nullopt;
  }
  if (magic == snapshot_allocator_magic) {
    const auto count = r.u32();
    if (!r.good() || count == 0 || count > st.cur_index - st.removed_entities.size() ||
        count > (r.size() - r.position()) / (sizeof(entityid_t) + sizeof(uint8_t))) return std::nullopt;
    size_t previous_index = 0;
    for (uint32_t i = 0; i < count; ++i) {
      const auto id = r.u32();
      const auto retired = r.u8();
      const auto entity_index = get_entityid_index(id);
      if (retired > 1 || (i != 0 && entity_index <= previous_index)) return std::nullopt;
      (retired != 0 ? st.retired_entities : st.recycled_entities).push_back(id);
      previous_index = entity_index;
    }
  }
  if (!staged.load_state(st)) {
    utils::warn("snapshot: invalid ECS allocator state for {} issued slots", st.cur_index);
    return std::nullopt;
  }

  const uint32_t block_count = r.u32();
  const auto& table = component_registry::table();
  if (!r.ok || block_count != table.size()) {
    utils::warn("snapshot: component block count {} does not match schema {}", block_count, table.size());
    return std::nullopt;
  }
  for (uint32_t b = 0; b < block_count && r.ok; ++b) {
    const uint32_t hash = r.u32();
    const uint32_t len = r.u32();
    if (!r.ok || hash != table[b].hash) {
      utils::warn("snapshot: component block {} has non-canonical or unexpected id 0x{:08x}", b, hash);
      return std::nullopt;
    }
    if (len > r.b.size() - r.pos) {
      utils::warn("snapshot: truncated component block 0x{:08x}", hash);
      return std::nullopt;
    }
    reader body{r.take(len)};
    table[b].load(&staged, body);
    if (!body.good() || body.position() != body.size()) {
      utils::warn("snapshot: component block 0x{:08x} did not consume its declared payload", hash);
      return std::nullopt;
    }
  }

  if (std::ranges::any_of(st.recycled_entities, [&](const entityid_t id) { return staged.exists(id); })) {
    utils::warn("snapshot: redundant ECS allocator generation for an entity with components");
    return std::nullopt;
  }
  return staged;
}

bool load_world(world* w, reader& r) {
  auto staged = stage_world(r);
  if (!staged.has_value()) {
    return false;
  }

  w->replace_state(std::move(*staged));
  return true;
}

} // namespace serial
} // namespace aesthetics
} // namespace devils_engine
