#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>

#include <doctest/doctest.h>
#include <gtl/phmap.hpp>

#include "devils_engine/aesthetics/serialization.h"
#include "devils_engine/aesthetics/sink.h"
#include "devils_engine/aesthetics/world.h"

using namespace devils_engine;

namespace {

struct pos {
  int32_t x = 0;
  int32_t y = 0;
};
struct vel {
  float dx = 0.0f;
  float dy = 0.0f;
};
struct ent_link {
  aesthetics::entityid_t target = aesthetics::invalid_entityid;
}; // ссылка на другую энтити

// сложный агрегат: контейнеры/строка/фикс-массив/владеющий указатель/хеш-мапа
struct rich {
  std::vector<int32_t> ints;
  std::string name;
  std::array<float, 3> vec;
  std::unique_ptr<int32_t> owned;
  gtl::flat_hash_map<int32_t, int32_t> table;
};

SERIALIZABLE_COMPONENT(pos)
SERIALIZABLE_COMPONENT(vel)
SERIALIZABLE_COMPONENT(ent_link)
SERIALIZABLE_COMPONENT(rich)

// внешний НЕ-агрегат (имитация glm::vec: есть пользовательские ctor'ы) — reflect его не осилит,
// сериализуется через specialization adapter'а (без зависимости aesthetics на glm).
struct vec3f {
  float x, y, z;
  vec3f() : x(0), y(0), z(0) {}
  vec3f(float a, float b, float c) : x(a), y(b), z(c) {}
};

} // namespace

namespace devils_engine::utils::serial {
template <>
struct adapter<vec3f> {
  static constexpr std::string_view name = "test.vec3f"; // кросс-компиляторный тег
  static void write(writer& w, const vec3f& v) {
    w.f32(v.x);
    w.f32(v.y);
    w.f32(v.z);
  }
  static void read(reader& r, vec3f& v) {
    v.x = r.f32();
    v.y = r.f32();
    v.z = r.f32();
  }
};
} // namespace devils_engine::utils::serial

namespace {

struct transform {
  vec3f pos;
  float scale = 1.0f;
}; // агрегат, содержащий адаптируемый тип

struct load_watcher : public aesthetics::basic_reciever<aesthetics::serial::snapshot_loaded_event> {
  int fired = 0;
  void receive(const aesthetics::serial::snapshot_loaded_event&) override {
    ++fired;
  }
};

} // namespace

SERIALIZABLE_COMPONENT(transform)

static_assert(std::is_const_v<std::remove_reference_t<
                decltype(aesthetics::serial::component_registry::table())>>);

TEST_CASE("component schema fingerprint freezes read-only registry [aesthetics::serial]") {
  const auto& before = aesthetics::serial::component_registry::table();
  CHECK_FALSE(before.empty());
  const uint32_t fingerprint = aesthetics::serial::component_registry::fingerprint();
  CHECK(aesthetics::serial::component_registry::frozen());
  CHECK(aesthetics::serial::component_registry::fingerprint() == fingerprint);
  CHECK(std::is_sorted(before.begin(), before.end(), [](const auto& left, const auto& right) {
    return left.hash < right.hash;
  }));
}

TEST_CASE("snapshot round-trips components, entity refs and generator state [aesthetics::serial]") {
  aesthetics::world w;

  const auto e0 = w.gen_entityid();
  const auto e1 = w.gen_entityid();
  const auto e2 = w.gen_entityid();

  w.create<pos>(e0, pos{1, 2});
  w.create<vel>(e0, vel{0.5f, -0.5f});
  w.create<pos>(e1, pos{3, 4});
  w.create<ent_link>(e2, ent_link{e0}); // держит полный entity_id (с версией) на e0

  w.remove_entity(e1); // e1 уходит во free-list -> проверяем и состояние генератора, и что удалённое не сериализуется

  std::vector<std::byte> buf;
  aesthetics::serial::out_t out{buf};
  aesthetics::serial::dump_world(&w, out);

  aesthetics::world w2;
  aesthetics::serial::in_t in{buf};
  REQUIRE(aesthetics::serial::load_world(&w2, in));

  SUBCASE("components restored") {
    const auto* p0 = w2.get<pos>(e0);
    REQUIRE(p0 != nullptr);
    CHECK(p0->x == 1);
    CHECK(p0->y == 2);

    const auto* v0 = w2.get<vel>(e0);
    REQUIRE(v0 != nullptr);
    CHECK(v0->dx == doctest::Approx(0.5f));
    CHECK(v0->dy == doctest::Approx(-0.5f));
  }

  SUBCASE("entity reference stays valid (full id incl. version restored)") {
    const auto* l = w2.get<ent_link>(e2);
    REQUIRE(l != nullptr);
    CHECK(l->target == e0);
    CHECK(w2.get<pos>(l->target) != nullptr); // ссылка реально разрешается в живую энтити
  }

  SUBCASE("removed entity is not present in the snapshot") {
    CHECK(w2.get<pos>(e1) == nullptr);
  }

  SUBCASE("generator continues exactly from restored state") {
    // free-list содержал e1 -> следующий id переиспользует его индекс с версией+1,
    // одинаково в оригинале и в загруженном мире.
    CHECK(w2.gen_entityid() == w.gen_entityid());
  }
}

TEST_CASE("snapshot preserves componentless recycled IDs and retired slots [aesthetics::serial]") {
  using namespace aesthetics;
  world source;
  const auto first = source.gen_entityid();
  const auto second = source.gen_entityid();
  const auto third = source.gen_entityid();
  auto retired = first;
  for (uint32_t generation = 1; generation <= maximum_entity_version; ++generation) {
    source.remove_entity(retired);
    retired = source.gen_entityid();
  }
  source.remove_entity(retired);
  source.remove_entity(second);
  const auto recycled = source.gen_entityid();
  CHECK(recycled == make_entityid(1, 1));
  source.remove_entity(third);

  const auto bytes = serial::dump_world(&source);
  serial::reader header{bytes};
  CHECK(header.u32() == serial::snapshot_allocator_magic);

  world restored;
  serial::reader input{bytes};
  REQUIRE(serial::load_world(&restored, input));
  CHECK(serial::dump_world(&restored) == bytes);
  CHECK(restored.create<pos>(first) == nullptr);
  CHECK(restored.create<pos>(second) == nullptr);
  CHECK(restored.gen_entityid() == make_entityid(2, 1));
  restored.remove_entity(recycled);
  CHECK(restored.gen_entityid() == make_entityid(1, 2));
  CHECK(restored.gen_entityid() == make_entityid(3, 0));
}

TEST_CASE("legacy checkpoint validates allocator membership without changing valid bytes [aesthetics::serial]") {
  using namespace aesthetics;
  world source;
  const auto first = source.gen_entityid();
  const auto second = source.gen_entityid();
  const auto third = source.gen_entityid();
  source.remove_entity(first);
  const auto recycled = source.gen_entityid();
  REQUIRE(source.create<pos>(recycled) != nullptr);
  source.remove_entity(second);
  source.remove_entity(third);

  auto bytes = serial::dump_world(&source);
  serial::reader header{bytes};
  REQUIRE(header.u32() == serial::snapshot_magic);
  header.skip(sizeof(uint32_t) + 2 * sizeof(uint64_t));
  const auto first_free = header.position();

  world restored;
  serial::reader input{bytes};
  REQUIRE(serial::load_world(&restored, input));
  CHECK(serial::dump_world(&restored) == bytes);

  SUBCASE("duplicate or out of range entries leave the destination unchanged") {
    serial::writer patch{bytes};
    patch.patch_u32(first_free + sizeof(entityid_t), second);
    serial::reader duplicate{bytes};
    CHECK_FALSE(serial::load_world(&restored, duplicate));

    patch.patch_u32(first_free + sizeof(entityid_t), make_entityid(3, 0));
    serial::reader out_of_range{bytes};
    CHECK_FALSE(serial::load_world(&restored, out_of_range));
    CHECK(restored.gen_entityid() == make_entityid(2, 1));
    CHECK(restored.gen_entityid() == make_entityid(1, 1));
  }
  SUBCASE("a component cannot claim a free slot") {
    serial::writer patch{bytes};
    patch.patch_u32(first_free, recycled);
    serial::reader conflicting{bytes};
    CHECK_FALSE(serial::load_world(&restored, conflicting));
    CHECK(restored.exists(recycled));
  }
  SUBCASE("a legacy free slot about to wrap becomes retired") {
    serial::writer patch{bytes};
    patch.patch_u32(first_free, make_entityid(1, maximum_entity_version));
    serial::reader legacy{bytes};
    REQUIRE(serial::load_world(&restored, legacy));
    CHECK(restored.gen_entityid() == make_entityid(2, 1));
    CHECK(restored.gen_entityid() == make_entityid(3, 0));
  }
}

TEST_CASE("schema/magic guard rejects incompatible snapshot without throwing [aesthetics::serial]") {
  aesthetics::world w;
  w.create<pos>(w.gen_entityid(), pos{7, 8});

  std::vector<std::byte> buf;
  aesthetics::serial::out_t out{buf};
  aesthetics::serial::dump_world(&w, out);

  SUBCASE("corrupted fingerprint -> false") {
    auto bad = buf;
    bad[4] = std::byte(std::to_integer<uint8_t>(bad[4]) ^ 0xFF); // fingerprint = байты [4..8)
    aesthetics::world w2;
    aesthetics::serial::in_t in{bad};
    CHECK_FALSE(aesthetics::serial::load_world(&w2, in));
  }

  SUBCASE("corrupted magic -> false") {
    auto bad = buf;
    bad[0] = std::byte(std::to_integer<uint8_t>(bad[0]) ^ 0xFF); // magic = байты [0..4)
    aesthetics::world w2;
    aesthetics::serial::in_t in{bad};
    CHECK_FALSE(aesthetics::serial::load_world(&w2, in));
  }
}

TEST_CASE("complex aggregate (vector/string/array/unique_ptr/flat_hash_map) round-trips [aesthetics::serial]") {
  aesthetics::world w;
  const auto e = w.gen_entityid();
  auto* r = w.create<rich>(e);
  REQUIRE(r != nullptr);
  r->ints = {1, 2, 3, 4};
  r->name = "hello world";
  r->vec = {1.5f, 2.5f, 3.5f};
  r->owned = std::make_unique<int32_t>(42);
  r->table[7] = 70;
  r->table[9] = 90;

  std::vector<std::byte> buf;
  aesthetics::serial::out_t out{buf};
  aesthetics::serial::dump_world(&w, out);

  aesthetics::world w2;
  aesthetics::serial::in_t in{buf};
  REQUIRE(aesthetics::serial::load_world(&w2, in));

  const auto* r2 = w2.get<rich>(e);
  REQUIRE(r2 != nullptr);
  CHECK(r2->ints == std::vector<int32_t>{1, 2, 3, 4});
  CHECK(r2->name == "hello world");
  CHECK(r2->vec[0] == doctest::Approx(1.5f));
  CHECK(r2->vec[2] == doctest::Approx(3.5f));
  REQUIRE(r2->owned != nullptr);
  CHECK(*r2->owned == 42);
  CHECK(r2->table.size() == 2);
  CHECK(r2->table.at(7) == 70);
  CHECK(r2->table.at(9) == 90);
}

TEST_CASE("adapter serializes external non-aggregate type (glm-like) [aesthetics::serial]") {
  aesthetics::world w;
  const auto e = w.gen_entityid();
  auto* t = w.create<transform>(e);
  t->pos = vec3f{1.5f, 2.5f, 3.5f};
  t->scale = 4.0f;

  std::vector<std::byte> buf;
  aesthetics::serial::out_t out{buf};
  aesthetics::serial::dump_world(&w, out);

  aesthetics::world w2;
  aesthetics::serial::in_t in{buf};
  REQUIRE(aesthetics::serial::load_world(&w2, in));

  const auto* t2 = w2.get<transform>(e);
  REQUIRE(t2 != nullptr);
  CHECK(t2->pos.x == doctest::Approx(1.5f));
  CHECK(t2->pos.y == doctest::Approx(2.5f));
  CHECK(t2->pos.z == doctest::Approx(3.5f));
  CHECK(t2->scale == doctest::Approx(4.0f));
}

TEST_CASE("load_world emits snapshot_loaded_event (signal to rebuild queries) [aesthetics::serial]") {
  aesthetics::world w;
  w.create<pos>(w.gen_entityid(), pos{1, 2});
  std::vector<std::byte> buf;
  aesthetics::serial::out_t out{buf};
  aesthetics::serial::dump_world(&w, out);

  aesthetics::world w2;
  load_watcher watcher;
  w2.subscribe<aesthetics::serial::snapshot_loaded_event>(&watcher);
  aesthetics::serial::in_t in{buf};
  REQUIRE(aesthetics::serial::load_world(&w2, in));
  CHECK(watcher.fired == 1);
  w2.unsubscribe<aesthetics::serial::snapshot_loaded_event>(&watcher);
}

TEST_CASE("materialized queries rebuild automatically after snapshot load [aesthetics::serial]") {
  aesthetics::world source;
  const auto both = source.gen_entityid();
  source.create<pos>(both, pos{1, 2});
  source.create<vel>(both, vel{3.0f, 4.0f});
  source.create<pos>(source.gen_entityid(), pos{5, 6});

  std::vector<std::byte> bytes;
  aesthetics::serial::out_t out{bytes};
  aesthetics::serial::dump_world(&source, out);

  aesthetics::world loaded;
  auto intersection = loaded.query<pos, vel>();
  auto union_query = loaded.lazy_query<pos, vel>();
  CHECK(intersection.size() == 0);
  CHECK(union_query.size() == 0);

  aesthetics::serial::in_t in{bytes};
  REQUIRE(aesthetics::serial::load_world(&loaded, in));
  CHECK(intersection.size() == 1);
  CHECK(union_query.size() == 2);
  CHECK(std::get<0>(intersection[0]) == both);
}

TEST_CASE("transactional world load preserves live state and subscriptions on every failure [aesthetics::serial]") {
  aesthetics::world source;
  const auto replacement = source.gen_entityid();
  source.create<pos>(replacement, pos{11, 12});
  source.create<vel>(replacement, vel{13.0f, 14.0f});
  const auto bytes = aesthetics::serial::dump_world(&source);

  aesthetics::world live;
  const auto original = live.gen_entityid();
  live.create<pos>(original, pos{1, 2});
  live.create<vel>(original, vel{3.0f, 4.0f});
  auto query = live.query<pos, vel>();
  load_watcher watcher;
  live.subscribe<aesthetics::serial::snapshot_loaded_event>(&watcher);
  const auto* const address = &live;

  // Inject a truncation at every byte.  stage_world may have constructed an arbitrary prefix, but
  // no rejected prefix is allowed to publish it or notify address-bound queries/systems.
  for (std::size_t size = 0; size < bytes.size(); ++size) {
    aesthetics::serial::reader in{std::span<const std::byte>{bytes}.first(size)};
    CHECK_FALSE(aesthetics::serial::load_world(&live, in));
    REQUIRE(live.get<pos>(original) != nullptr);
    CHECK(live.get<pos>(original)->x == 1);
    CHECK(query.size() == 1);
    CHECK(std::get<0>(query[0]) == original);
    CHECK(watcher.fired == 0);
    CHECK(&live == address);
  }

  aesthetics::serial::reader valid{bytes};
  REQUIRE(aesthetics::serial::load_world(&live, valid));
  CHECK(&live == address);
  CHECK(watcher.fired == 1);
  CHECK(query.size() == 1);
  CHECK(std::get<0>(query[0]) == replacement);
  REQUIRE(live.get<pos>(replacement) != nullptr);
  CHECK(live.get<pos>(replacement)->x == 11);
  live.unsubscribe<aesthetics::serial::snapshot_loaded_event>(&watcher);
}

TEST_CASE("empty world round-trips [aesthetics::serial]") {
  aesthetics::world w;
  std::vector<std::byte> buf;
  aesthetics::serial::out_t out{buf};
  aesthetics::serial::dump_world(&w, out);

  aesthetics::world w2;
  aesthetics::serial::in_t in{buf};
  CHECK(aesthetics::serial::load_world(&w2, in));
}

TEST_CASE("hash-map serializes deterministically regardless of capacity/order [aesthetics::serial]") {
  // одинаковое содержимое, разный capacity -> разный порядок итерации flat_hash_map;
  // сортировка по ключу в serialize_det должна дать ИДЕНТИЧНЫЕ байты.
  gtl::flat_hash_map<int32_t, int32_t> a;
  gtl::flat_hash_map<int32_t, int32_t> b;
  b.reserve(1024);
  for (int32_t i = 0; i < 100; ++i) {
    a[i] = i * 7;
    b[i] = i * 7;
  }

  std::vector<std::byte> ba, bb;
  aesthetics::serial::writer oa{ba};
  aesthetics::serial::writer ob{bb};
  aesthetics::serial::serialize(oa, a);
  aesthetics::serial::serialize(ob, b);
  CHECK(ba == bb);
}

TEST_CASE("sink pack/unpack round-trips with compression + checksum [aesthetics::serial]") {
  aesthetics::world w;
  const auto e = w.gen_entityid();
  w.create<pos>(e, pos{11, 22});
  auto* r = w.create<rich>(e);
  r->name = "sink test";
  r->ints = {5, 6, 7};
  r->table[1] = 10;

  SUBCASE("network policy (light compression, no screenshot)") {
    const auto bytes = aesthetics::serial::pack(&w, aesthetics::serial::network_policy);
    aesthetics::world w2;
    REQUIRE(aesthetics::serial::unpack(bytes, &w2));
    CHECK(w2.get<pos>(e)->x == 11);
    CHECK(w2.get<rich>(e)->name == "sink test");
    CHECK(w2.get<rich>(e)->table.at(1) == 10);
  }

  SUBCASE("disk policy with embedded screenshot") {
    const std::vector<uint8_t> shot = {0x89, 'P', 'N', 'G', 1, 2, 3, 4};
    const auto bytes = aesthetics::serial::pack(&w, aesthetics::serial::disk_policy, shot);
    aesthetics::world w2;
    std::vector<uint8_t> shot_out;
    REQUIRE(aesthetics::serial::unpack(bytes, &w2, &shot_out));
    CHECK(shot_out == shot);
    CHECK(w2.get<pos>(e)->x == 11);
  }

  SUBCASE("corrupted payload fails checksum") {
    auto bytes = aesthetics::serial::pack(&w, aesthetics::serial::network_policy);
    bytes.back() ^= std::byte{0xff}; // портим последний байт payload
    aesthetics::world w2;
    CHECK_FALSE(aesthetics::serial::unpack(bytes, &w2));
  }

  SUBCASE("valid envelope with trailing world bytes leaves world and preview unchanged") {
    auto raw = aesthetics::serial::dump_world(&w);
    raw.push_back(std::byte{1});
    const std::vector<uint8_t> shot{1, 2, 3};
    const auto bytes = aesthetics::serial::seal(raw, aesthetics::serial::disk_policy, shot);
    aesthetics::world destination;
    destination.create<pos>(destination.gen_entityid(), pos{77, 88});
    const auto before = aesthetics::serial::dump_world(&destination);
    std::vector<uint8_t> preview{9};
    CHECK_FALSE(aesthetics::serial::unpack(bytes, &destination, &preview));
    CHECK(aesthetics::serial::dump_world(&destination) == before);
    CHECK(preview == std::vector<uint8_t>{9});
  }
}
