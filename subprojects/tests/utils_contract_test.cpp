#include "devils_engine/utils/numeric.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <barrier>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <doctest/doctest.h>

#include "devils_engine/utils/atomic_file.h"
#include "devils_engine/utils/deterministic_math.h"
#include "devils_engine/utils/deterministic_sort.h"
#include "devils_engine/utils/platform.h"
#include "devils_engine/utils/event_dispatcher.h"
#include "devils_engine/utils/fileio.h"
#include "devils_engine/utils/hash.h"
#include "devils_engine/utils/memory_pool.h"
#include "devils_engine/utils/root.h"
#include "devils_engine/utils/stack_allocator.h"
#include "devils_engine/utils/string_id.h"
#include "devils_engine/utils/type_traits.h"

using namespace devils_engine;

namespace {

struct event_a {
  int value;
};

struct event_b {
  std::string value;
};

struct pooled_node {
  static inline int alive_count = 0;

  int value;
  void* free_list_storage;

  explicit pooled_node(const int value_) noexcept : value(value_), free_list_storage(nullptr) {
    ++alive_count;
  }
  ~pooled_node() noexcept {
    --alive_count;
  }
};

struct alignas(64) over_aligned_node {
  std::uint64_t value;
  std::byte padding[64 - sizeof(std::uint64_t)];
};

struct fixed_pool_small_object {
  int value;
};

struct fixed_pool_large_object {
  std::byte bytes[32];
};

struct alignas(32) fixed_pool_over_aligned_object {
  int value;
};

} // namespace

TEST_CASE("deterministic_sort pins equivalent-element permutation [utils::deterministic_sort]") {
  struct item {
    int key;
    int original;
  };
  std::array<item, 40> values{};
  for (int i = 0; i < int(values.size()); ++i) values[size_t(i)] = {i % 5, i};

  utils::deterministic_sort(values.begin(), values.end(), [](const item& left, const item& right) {
    return left.key < right.key;
  });

  constexpr std::array expected{
    0, 5, 10, 15, 35, 20, 30, 25,
    1, 31, 6, 36, 11, 16, 21, 26,
    2, 7, 37, 12, 17, 32, 22, 27,
    38, 8, 33, 28, 23, 18, 13, 3,
    24, 29, 19, 14, 34, 9, 4, 39};
  for (size_t i = 0; i < values.size(); ++i) CHECK(values[i].original == expected[i]);

  // Canonical callers should normally make the order total themselves.
  utils::deterministic_sort(values.begin(), values.end(), [](const item& left, const item& right) {
    return left.key < right.key || (left.key == right.key && left.original < right.original);
  });
  for (size_t i = 1; i < values.size(); ++i) {
    CHECK(values[i - 1].key <= values[i].key);
    if (values[i - 1].key == values[i].key)
      CHECK(values[i - 1].original < values[i].original);
  }
}

TEST_CASE("deterministic trigonometry preserves signed zero [utils::deterministic_math]") {
  const auto positive = utils::deterministic::sin_cos(0.0f);
  const auto negative = utils::deterministic::sin_cos(-0.0f);
  CHECK(std::bit_cast<uint32_t>(positive.sine) == UINT32_C(0x00000000));
  CHECK(std::bit_cast<uint32_t>(negative.sine) == UINT32_C(0x80000000));
  CHECK(std::bit_cast<uint32_t>(positive.cosine) == UINT32_C(0x3f800000));
  CHECK(std::bit_cast<uint32_t>(negative.cosine) == UINT32_C(0x3f800000));
}

TEST_CASE("deterministic trigonometry has a declared reduction range [utils::deterministic_math]") {
  constexpr uint32_t canonical_nan = UINT32_C(0x7fc00000);
  CHECK(utils::deterministic::is_supported_angle(utils::deterministic::max_abs_angle));
  CHECK(utils::deterministic::is_supported_angle(-utils::deterministic::max_abs_angle));
  CHECK_FALSE(utils::deterministic::is_supported_angle(100001.0f));
  CHECK_FALSE(utils::deterministic::is_supported_angle(
      std::bit_cast<float>(UINT32_C(0x7f800000))));

  const auto outside = utils::deterministic::sin_cos(100001.0f);
  CHECK(std::bit_cast<uint32_t>(outside.sine) == canonical_nan);
  CHECK(std::bit_cast<uint32_t>(outside.cosine) == canonical_nan);
}

TEST_CASE("murmur3 hashes canonical binary bytes [utils::hash]") {
  constexpr std::array<std::byte, 4> bytes{
    std::byte{0x00}, std::byte{0x7f}, std::byte{0x80}, std::byte{0xff}};
  constexpr std::array<char, 4> chars{
    char(0x00), char(0x7f), char(0x80), char(0xff)};

  static_assert(utils::murmur_hash3_32(std::string_view{"foo"}, 0) == UINT32_C(0xf6a5c420));
  static_assert(
    utils::murmur_hash3_32(std::span<const std::byte>{bytes}, 0) ==
    utils::murmur_hash3_32(std::string_view{chars.data(), chars.size()}, 0));

  CHECK(
    utils::murmur_hash3_32(std::span<const std::byte>{bytes}) ==
    utils::murmur_hash3_32(std::string_view{chars.data(), chars.size()}));
}

namespace {
  // Из этих имён строятся идентичности (id компонентов, хеши схем), поэтому они обязаны совпадать
  // у GCC ("long unsigned int") и MSVC ("unsigned __int64").
  static_assert(utils::type_name<uint64_t>() == "uint64_t");
  static_assert(utils::type_name<int64_t>() == "int64_t");
  static_assert(utils::type_name<int32_t>() == "int32_t");
  static_assert(utils::type_name<uint8_t>() == "uint8_t");
  static_assert(utils::type_name<int8_t>() == "int8_t");
  static_assert(utils::type_name<char>() == "char");
  static_assert(utils::type_name<bool>() == "bool");
  static_assert(utils::type_name<float>() == "float");
  static_assert(utils::type_name<double>() == "double");
  static_assert(utils::type_name<std::string>() == "std::string");
  static_assert(utils::type_name<std::string_view>() == "std::string_view");
  static_assert(utils::type_id<uint64_t>() == utils::murmur_hash64A("uint64_t"));
  static_assert(utils::type_id<std::string>() == utils::murmur_hash64A("std::string"));
  // Модификаторы не меняют идентичность типа; указатель — другой тип.
  static_assert(utils::type_id<const std::string&>() == utils::type_id<std::string>());
  static_assert(utils::type_id<const std::string>() == utils::type_id<std::string>());
  static_assert(utils::type_id<std::string&&>() == utils::type_id<std::string>());
  static_assert(utils::type_id<volatile int32_t&>() == utils::type_id<int32_t>());
  static_assert(utils::type_id<int32_t*>() != utils::type_id<int32_t>());
  // long и long long — разные типы одного размера: каноническое имя получает только тот, что
  // является псевдонимом фиксированной ширины, иначе у двух типов был бы один type_id.
  static_assert(utils::type_id<long>() != utils::type_id<long long>());
  static_assert(utils::type_id<int>() != utils::type_id<long>());
} // namespace

TEST_CASE("string_pool keeps stable dense ids and supports lookup [utils::string_id][example]") {
  utils::string_pool<> pool;

  CHECK(pool.empty());
  const auto grass = pool.reg("grass");
  const auto stone = pool.reg("stone");
  const auto grass_again = pool.reg("grass");

  CHECK(grass == 0);
  CHECK(stone == 1);
  CHECK(grass_again == grass);
  CHECK(pool.size() == 2);
  CHECK(pool.contains("stone"));
  CHECK(pool.lookup("missing") == utils::invalid_id);
  CHECK(pool.name(grass) == "grass");
  CHECK(pool.name(stone) == "stone");
  CHECK(pool.name(99).empty());

  pool.clear();
  CHECK(pool.empty());
  CHECK(pool.lookup("grass") == utils::invalid_id);
}

TEST_CASE("event_dispatcher2 stores independent typed event batches [utils::event_dispatcher2]") {
  utils::event_dispatcher2<1003> dispatcher;

  CHECK(dispatcher.read<event_a>().empty());

  dispatcher.submit(event_a{3}, event_a{1}, event_a{2});
  dispatcher.submit(std::vector<event_b>{event_b{"first"}, event_b{"second"}});

  dispatcher.sort<event_a>([](const event_a& l, const event_a& r) {
    return l.value < r.value;
  });

  auto events_a = dispatcher.read<event_a>();
  REQUIRE(events_a.size() == 3);
  CHECK(events_a[0].value == 1);
  CHECK(events_a[1].value == 2);
  CHECK(events_a[2].value == 3);

  const auto events_b = dispatcher.consume<event_b>();
  REQUIRE(events_b.size() == 2);
  CHECK(events_b[0].value == "first");
  CHECK(events_b[1].value == "second");
  CHECK(dispatcher.read<event_b>().empty());

  dispatcher.clear_all();
  CHECK(dispatcher.read<event_a>().empty());
}

TEST_CASE("memory_pool allocates aligned objects and reuses destroyed slots [utils::memory_pool]") {
  pooled_node::alive_count = 0;
  utils::memory_pool<pooled_node, sizeof(pooled_node) * 8> pool;

  auto* first = pool.create(1);
  auto* second = pool.create(2);
  REQUIRE(first != nullptr);
  REQUIRE(second != nullptr);
  CHECK(first->value == 1);
  CHECK(second->value == 2);
  CHECK(pooled_node::alive_count == 2);
  CHECK(pool.blocks_allocated() == 1);

  pool.destroy(first);
  CHECK(pooled_node::alive_count == 1);

  auto* reused = pool.create(3);
  CHECK(reused == first);
  CHECK(reused->value == 3);
  CHECK(pooled_node::alive_count == 2);

  pool.destroy(second);
  pool.destroy(reused);
  CHECK(pooled_node::alive_count == 0);
}

TEST_CASE("memory_pool reports the real per-block capacity [utils::memory_pool]") {
  utils::memory_pool<pooled_node, sizeof(pooled_node) * 4> pool;
  const size_t block_elem_count = pool.block_elem_count();
  REQUIRE(block_elem_count > 0);

  std::vector<pooled_node*> nodes;
  nodes.reserve(block_elem_count + 1);
  for (size_t i = 0; i < block_elem_count; ++i) {
    nodes.push_back(pool.create(static_cast<int>(i)));
  }

  CHECK(pool.blocks_allocated() == 1);
  nodes.push_back(pool.create(99));
  CHECK(pool.blocks_allocated() == 2);

  for (auto* node : nodes) {
    pool.destroy(node);
  }
}

TEST_CASE("memory_pool supports over-aligned object types [utils::memory_pool]") {
  utils::memory_pool<over_aligned_node, sizeof(over_aligned_node) * 2> pool;

  auto* node = pool.create();
  REQUIRE(node != nullptr);
  CHECK(reinterpret_cast<std::uintptr_t>(node) % alignof(over_aligned_node) == 0);

  pool.destroy(node);
}

TEST_CASE("stack_allocator is linear, aligned, and reusable after clear [utils::stack_allocator]") {
  utils::stack_allocator allocator(64, 16);

  auto* first = allocator.allocate(1);
  auto* second = allocator.allocate(17);
  REQUIRE(first != nullptr);
  REQUIRE(second != nullptr);
  CHECK(reinterpret_cast<std::uintptr_t>(first) % 16 == 0);
  CHECK(reinterpret_cast<std::uintptr_t>(second) % 16 == 0);
  CHECK(allocator.size() == 48);

  CHECK(allocator.allocate(32) == nullptr);
  CHECK(allocator.size() == 48);

  allocator.clear();
  CHECK(allocator.size() == 0);
  CHECK(allocator.allocate(64) == allocator.data());
}

TEST_CASE("stack_allocator_mt does not consume capacity on failed allocation [utils::stack_allocator_mt]") {
  utils::stack_allocator_mt allocator(32, 16);

  REQUIRE(allocator.allocate(16) != nullptr);
  CHECK(allocator.allocated_size() == 16);

  CHECK(allocator.allocate(64) == nullptr);
  CHECK(allocator.allocated_size() == 16);

  REQUIRE(allocator.allocate(16) != nullptr);
  CHECK(allocator.allocated_size() == 32);
  CHECK(allocator.allocate(16) == nullptr);
  CHECK(allocator.allocated_size() == 32);
}

TEST_CASE("fixed_pool_mt issues only complete aligned blocks [utils::fixed_pool_mt]") {
  utils::fixed_pool_mt pool(24, 16, 8);
  auto* block = static_cast<std::byte*>(pool.allocate());
  REQUIRE(block != nullptr);
  CHECK(reinterpret_cast<std::uintptr_t>(block) % 8 == 0);
  REQUIRE(pool.allocate() == nullptr);
  std::fill_n(block, pool.block_size(), std::byte{42});
  pool.free(block);
  CHECK(pool.allocate() == block);

  utils::fixed_pool_mt partial(8, 16, 8);
  CHECK(partial.allocate() == nullptr);

  utils::fixed_pool_mt small(16, 1, 1);
  auto* first = small.allocate();
  REQUIRE(first != nullptr);
  CHECK(small.block_size() >= sizeof(void*));
  CHECK(reinterpret_cast<std::uintptr_t>(first) % alignof(void*) == 0);
}

TEST_CASE("fixed_pool_mt preserves exclusive ownership during concurrent reuse [utils::fixed_pool_mt]") {
  constexpr size_t block_count = 8;
  constexpr size_t block_size = 64;
  utils::fixed_pool_mt pool(block_count * block_size, block_size, 16);
  std::array<void*, block_count> blocks;
  for (auto& block : blocks) {
    block = pool.allocate();
    REQUIRE(block != nullptr);
  }
  for (auto* block : blocks) pool.free(block);

  std::array<std::atomic<bool>, block_count> in_use{};
  std::atomic<bool> failed = false;
  std::barrier start(static_cast<std::ptrdiff_t>(block_count));
  std::array<std::jthread, block_count> workers;
  for (auto& worker : workers) {
    worker = std::jthread([&] {
      start.arrive_and_wait();
      for (size_t i = 0; i < 20'000 && !failed.load(); ++i) {
        auto* block = pool.allocate();
        const auto found = std::find(blocks.begin(), blocks.end(), block);
        if (found == blocks.end()) {
          failed.store(true);
          return;
        }
        auto& owned = in_use[found - blocks.begin()];
        if (owned.exchange(true)) {
          failed.store(true);
          return;
        }
        if (i % 64 == 0) std::this_thread::yield();
        owned.store(false);
        pool.free(block);
      }
    });
  }
  for (auto& worker : workers) worker.join();
  REQUIRE_FALSE(failed.load());

  for (size_t i = 0; i < block_count; ++i) {
    auto* block = pool.allocate();
    const auto found = std::find(blocks.begin(), blocks.end(), block);
    REQUIRE(found != blocks.end());
    CHECK_FALSE(in_use[found - blocks.begin()].exchange(true));
  }
  CHECK(pool.allocate() == nullptr);
}

TEST_CASE("fixed_pool_mt create rejects objects that do not fit the block contract [utils::fixed_pool_mt]") {
  utils::fixed_pool_mt pool(32, 16, 16);

  CHECK_THROWS_AS(pool.create<fixed_pool_large_object>(), std::runtime_error);

  auto* first = pool.create<fixed_pool_small_object>();
  auto* second = pool.create<fixed_pool_small_object>();
  REQUIRE(first != nullptr);
  REQUIRE(second != nullptr);
  CHECK(pool.allocate() == nullptr);

  pool.destroy(first);
  pool.destroy(second);

  utils::fixed_pool_mt alignment_pool(64, 64, 16);
  CHECK_THROWS_AS(alignment_pool.create<fixed_pool_over_aligned_object>(), std::runtime_error);
  CHECK(alignment_pool.allocate() != nullptr);
}

#if defined(__linux__)
TEST_CASE("file_io write and append report output failures [utils::fileio]") {
  if (!std::filesystem::exists("/dev/full")) {
    MESSAGE("skipped without /dev/full");
    return;
  }

  const std::string small = "x";
  const std::string large(65'536, 'x');
  CHECK_FALSE(file_io::write(small, "/dev/full"));
  CHECK_FALSE(file_io::write(large, "/dev/full"));
  CHECK_FALSE(file_io::append(small, "/dev/full"));
  CHECK_FALSE(file_io::append(large, "/dev/full"));
}
#endif

TEST_CASE("file_io::read names why a file was not read [utils::fileio]") {
  namespace fs = std::filesystem;

  const auto root = fs::temp_directory_path() / "devils_engine_fileio_read_test";
  fs::remove_all(root);
  fs::create_directories(root);
  const auto file = (root / "data.bin").generic_string();
  const auto empty = (root / "empty.bin").generic_string();
  const std::string bytes("ab\0c", 4);
  REQUIRE(file_io::write(bytes, file, file_io::type::binary));
  REQUIRE(file_io::write(std::string(), empty, file_io::type::binary));

  const auto as_bytes = file_io::read(file);
  REQUIRE(as_bytes.has_value());
  REQUIRE(as_bytes->size() == 4);
  CHECK((*as_bytes)[2] == std::byte{0});
  CHECK((*as_bytes)[3] == std::byte{'c'});
  const auto as_chars = file_io::read<char>(file);
  REQUIRE(as_chars.has_value());
  CHECK(std::string(as_chars->begin(), as_chars->end()) == bytes);
  REQUIRE(file_io::append(std::span<const char>(bytes), file));
  REQUIRE(file_io::append(std::span<const char>{}, file));
  const auto appended = file_io::read<char>(file);
  REQUIRE(appended.has_value());
  CHECK(std::string(appended->begin(), appended->end()) == bytes + bytes);
  CHECK(file_io::read<uint8_t>(empty).value().empty()); // пустой файл — годные 0 байт, не ошибка
  CHECK(file_io::read_text(empty) == std::string());

  const auto missing = file_io::read((root / "missing.bin").generic_string());
  REQUIRE_FALSE(missing.has_value());
  CHECK(missing.error() == file_io::read_error::not_found);
  CHECK(file_io::read_text((root / "missing.txt").generic_string()).error() == file_io::read_error::not_found);

  const auto directory = file_io::read(root.generic_string());
  REQUIRE_FALSE(directory.has_value());
  CHECK(directory.error() == file_io::read_error::not_regular);
  CHECK(file_io::read_text(root.generic_string()).error() == file_io::read_error::not_regular);
  CHECK(file_io::describe(file_io::read_error::not_found) == "not found");

  fs::remove_all(root);
}

TEST_CASE("atomic file transaction replaces only at commit [utils::atomic_file][example]") {
  namespace fs = std::filesystem;

  const auto directory = fs::temp_directory_path() / "devils_engine_atomic_file_commit_test";
  fs::remove_all(directory);
  fs::create_directories(directory);

  const auto root = utils::root::open(directory.generic_string());
  REQUIRE(root.has_value());
  const auto target = root->resolve("settings.tavl");
  REQUIRE(target.has_value());
  REQUIRE(file_io::write(std::string("old"), *target));

  auto transaction = file_io::atomic_file_transaction::begin(*target);
  REQUIRE(transaction.has_value());
  CHECK(transaction->active());
  CHECK_FALSE(transaction->committed());
  REQUIRE(transaction->write("new ").has_value());
  REQUIRE(transaction->write("content").has_value());
  CHECK(file_io::read_text(*target) == "old");
  CHECK(fs::exists(*target + ".tmp"));

  REQUIRE(transaction->commit().has_value());
  CHECK_FALSE(transaction->active());
  CHECK(transaction->committed());
  CHECK(file_io::read_text(*target) == "new content");
  CHECK_FALSE(fs::exists(*target + ".tmp"));

  const auto second_commit = transaction->commit();
  REQUIRE_FALSE(second_commit.has_value());
  CHECK(second_commit.error().stage == file_io::atomic_file_stage::invalid_state);
  CHECK(second_commit.error().replacement_committed);

  fs::remove_all(directory);
}

TEST_CASE("aborted atomic file transaction preserves destination [utils::atomic_file]") {
  namespace fs = std::filesystem;

  const auto root = fs::temp_directory_path() / "devils_engine_atomic_file_abort_test";
  const auto target = root / "save.bin";
  fs::remove_all(root);
  fs::create_directories(root);
  REQUIRE(file_io::write(std::string("committed"), target.generic_string()));

  {
    auto transaction = file_io::atomic_file_transaction::begin(target.generic_string());
    REQUIRE(transaction.has_value());
    REQUIRE(transaction->write("partial replacement").has_value());
    CHECK(file_io::read_text(target.generic_string()) == "committed");
  }

  CHECK(file_io::read_text(target.generic_string()) == "committed");
  CHECK_FALSE(fs::exists(target.generic_string() + ".tmp"));
  fs::remove_all(root);
}

TEST_CASE("atomic file recovery removes stale temporary before retry [utils::atomic_file]") {
  namespace fs = std::filesystem;

  const auto root = fs::temp_directory_path() / "devils_engine_atomic_file_recovery_test";
  const auto target = root / "slot.bin";
  const auto temporary = fs::path(target.generic_string() + ".tmp");
  fs::remove_all(root);
  fs::create_directories(root);
  REQUIRE(file_io::write(std::string("stable"), target.generic_string()));
  REQUIRE(file_io::write(std::string("crash debris"), temporary.generic_string()));

  const auto blocked = file_io::atomic_file_transaction::begin(target.generic_string());
  REQUIRE_FALSE(blocked.has_value());
  CHECK(blocked.error().stage == file_io::atomic_file_stage::create_temporary);
  CHECK(blocked.error().code == std::errc::file_exists);
  CHECK(file_io::read_text(target.generic_string()) == "stable");

  const auto recovered = file_io::recover_atomic_file(target.generic_string());
  REQUIRE(recovered.has_value());
  CHECK(*recovered);
  CHECK_FALSE(fs::exists(temporary));
  CHECK(file_io::read_text(target.generic_string()) == "stable");

  const auto nothing_to_recover = file_io::recover_atomic_file(target.generic_string());
  REQUIRE(nothing_to_recover.has_value());
  CHECK_FALSE(*nothing_to_recover);
  REQUIRE(file_io::atomic_replace(target.generic_string(), "next").has_value());
  CHECK(file_io::read_text(target.generic_string()) == "next");

  fs::remove_all(root);
}

TEST_CASE("atomic file reports validation failures without artifacts [utils::atomic_file]") {
  namespace fs = std::filesystem;

  const auto root = fs::temp_directory_path() / "devils_engine_atomic_file_failure_test";
  fs::remove_all(root);
  fs::create_directories(root);

  const auto missing_target = root / "missing" / "slot.bin";
  const auto missing = file_io::atomic_replace(missing_target.generic_string(), "data");
  REQUIRE_FALSE(missing.has_value());
  CHECK(missing.error().stage == file_io::atomic_file_stage::validate_target);
  CHECK_FALSE(missing.error().replacement_committed);
  CHECK_FALSE(fs::exists(missing_target));
  CHECK_FALSE(fs::exists(missing_target.generic_string() + ".tmp"));

  const auto directory_target = root / "directory";
  fs::create_directories(directory_target);
  const auto directory = file_io::atomic_replace(directory_target.generic_string(), "data");
  REQUIRE_FALSE(directory.has_value());
  CHECK(directory.error().stage == file_io::atomic_file_stage::validate_target);
  CHECK(directory.error().code == std::errc::is_a_directory);
  CHECK(fs::is_directory(directory_target));

  fs::remove_all(root);
}

TEST_CASE("atomic file reports replace failure before commit [utils::atomic_file]") {
  namespace fs = std::filesystem;

  const auto root = fs::temp_directory_path() / "devils_engine_atomic_file_replace_failure_test";
  const auto target = root / "slot.bin";
  const auto backup = root / "slot.backup";
  fs::remove_all(root);
  fs::create_directories(root);
  REQUIRE(file_io::write(std::string("old"), target.generic_string()));

  auto transaction = file_io::atomic_file_transaction::begin(target.generic_string());
  REQUIRE(transaction.has_value());
  REQUIRE(transaction->write("new").has_value());

  fs::rename(target, backup);
  fs::create_directories(target);
  const auto failed = transaction->commit();
  REQUIRE_FALSE(failed.has_value());
  CHECK(failed.error().stage == file_io::atomic_file_stage::replace);
  CHECK_FALSE(failed.error().replacement_committed);
  CHECK(fs::is_directory(target));
  CHECK(fs::exists(target.generic_string() + ".tmp"));

  transaction->abort();
  CHECK_FALSE(fs::exists(target.generic_string() + ".tmp"));
  fs::remove_all(target);
  fs::rename(backup, target);
  CHECK(file_io::read_text(target.generic_string()) == "old");

  fs::remove_all(root);
}

TEST_CASE("variadic minimum considers every argument") {
  CHECK(devils_engine::utils::min(9, 1, 7) == 1);
  CHECK(devils_engine::utils::min(9, 7, 1, 5) == 1);
  CHECK(devils_engine::utils::min(1, 1, 1) == 1);
  const int a = 9, b = 1, c = 7, tied = 1;
  CHECK(&devils_engine::utils::min(a, b, c) == &b);
  CHECK(&devils_engine::utils::min(b, tied, c) == &b);
}

// Отчёт о процессоре: если исполняемый файл вообще запустился, проверка набора инструкций прошла,
// значит всё, под что собран код, у процессора есть.
TEST_CASE("query_cpu reports the processor and covers the build's instruction set") {
  const auto cpu = devils_engine::utils::query_cpu();
  REQUIRE_FALSE(cpu.name.empty());
  CHECK(cpu.cores > 0);
  CHECK(cpu.logical_processors >= cpu.cores);
  std::string word;
  for (const char c : cpu.required_isa + " ") {
    if (c != ' ') {
      word += c;
      continue;
    }
    if (!word.empty()) {
      CHECK_MESSAGE((" " + cpu.isa + " ").find(" " + word + " ") != std::string::npos, word);
    }
    word.clear();
  }
  CHECK_FALSE(devils_engine::utils::describe(cpu).empty());
}
