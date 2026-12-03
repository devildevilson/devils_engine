#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

#include <doctest/doctest.h>

#include "devils_engine/demiurg/module_interface.h"
#include "devils_engine/demiurg/module_system.h"
#include "devils_engine/demiurg/resource_base.h"
#include "devils_engine/demiurg/resource_loader.h"
#include "devils_engine/demiurg/resource_path.h"
#include "devils_engine/demiurg/resource_system.h"
#include "devils_engine/demiurg/synchronous_loader.h"
#include "devils_engine/utils/core.h"
#include "devils_engine/utils/safe_handle.h"

using namespace devils_engine;

namespace {

class staged_pipeline_resource final : public demiurg::resource_interface {
public:
  int read_config_count = 0;
  int compile_cpu_count = 0;
  int commit_gpu_count = 0;
  int release_gpu_count = 0;
  int unload_cpu_count = 0;

  staged_pipeline_resource() {
    set_flag(demiurg::resource_flags::warm_and_hot_same, false);
  }

  int32_t top_state() const override {
    return 3;
  }

  bool is_external_step(const int32_t from) const override {
    return from == 2;
  }

  void load_step(const int32_t from, const utils::safe_handle_t&) override {
    switch (from) {
      case 0: ++read_config_count; break;
      case 1: ++compile_cpu_count; break;
      case 2: ++commit_gpu_count; break;
      default: FAIL("unexpected load step");
    }
  }

  void unload_step(const int32_t from, const utils::safe_handle_t&) override {
    switch (from) {
      case 3: ++release_gpu_count; break;
      case 2: ++unload_cpu_count; break;
      default: break;
    }
  }

  void render_commit() {
    load(utils::safe_handle_t(this));
  }

  void render_release() {
    unload(utils::safe_handle_t(this));
  }

  void load_cold(const utils::safe_handle_t&) override {}
  void load_warm(const utils::safe_handle_t&) override {}
  void unload_warm(const utils::safe_handle_t&) override {}
  void unload_hot(const utils::safe_handle_t&) override {}
};

class cpu_ready_resource final : public demiurg::resource_interface {
public:
  int load_count = 0;
  int unload_count = 0;

  cpu_ready_resource() {
    set_flag(demiurg::resource_flags::warm_and_hot_same, true);
  }

  void load_cold(const utils::safe_handle_t&) override {
    ++load_count;
  }
  void load_warm(const utils::safe_handle_t&) override {}
  void unload_warm(const utils::safe_handle_t&) override {
    ++unload_count;
  }
  void unload_hot(const utils::safe_handle_t&) override {}
};

class manifest_test_resource final : public demiurg::resource_interface {
public:
  explicit manifest_test_resource(size_t& destroyed) : destroyed(destroyed) {}
  ~manifest_test_resource() override { ++destroyed; }

  std::string loaded_section;

  void load_cold(const utils::safe_handle_t&) override {
    loaded_section = list_section;
  }

  void load_warm(const utils::safe_handle_t&) override {}
  void unload_warm(const utils::safe_handle_t&) override {}
  void unload_hot(const utils::safe_handle_t&) override {}

private:
  size_t& destroyed;
};

class list_test_resource final : public demiurg::resource_interface {
public:
  void load_cold(const utils::safe_handle_t&) override {}
  void load_warm(const utils::safe_handle_t&) override {}
  void unload_warm(const utils::safe_handle_t&) override {}
  void unload_hot(const utils::safe_handle_t&) override {}
};

class text_config final : public demiurg::resource_interface {
public:
  text_config() {
    set_flag(demiurg::resource_flags::warm_and_hot_same, true);
  }

  void load_cold(const utils::safe_handle_t&) override { text = module->load_text(path); }
  void load_warm(const utils::safe_handle_t&) override {}
  void unload_warm(const utils::safe_handle_t&) override { text.clear(); }
  void unload_hot(const utils::safe_handle_t&) override {}

  std::string text;
};

class direct_cold_unload_resource final : public demiurg::resource_interface {
public:
  int load_cold_count = 0;
  int load_warm_count = 0;
  int unload_warm_count = 0;
  int unload_hot_count = 0;

  direct_cold_unload_resource() {
    set_flag(demiurg::resource_flags::warm_and_hot_same, false);
    set_flag(demiurg::resource_flags::hot_unload_to_cold, true);
  }

  void load_cold(const utils::safe_handle_t&) override {
    ++load_cold_count;
  }
  void load_warm(const utils::safe_handle_t&) override {
    ++load_warm_count;
  }
  void unload_warm(const utils::safe_handle_t&) override {
    ++unload_warm_count;
  }
  void unload_hot(const utils::safe_handle_t&) override {
    ++unload_hot_count;
  }
};

} // namespace

TEST_CASE("demiurg loads a relative config reference from a module [demiurg][example]") {
  namespace fs = std::filesystem;
  const auto root = fs::temp_directory_path() / "devils_engine_demiurg_config_example";
  fs::create_directories(root / "core" / "scenes" / "shared");
  {
    std::ofstream config(root / "core" / "scenes" / "shared" / "player.v2.tavl");
    REQUIRE(config.good());
    config << "speed = 5\n";
  }

  demiurg::module_system modules(root.generic_string() + "/");
  modules.load_modules({demiurg::module_system::list_entry{"core/", "", ""}});
  demiurg::resource_system resources;
  resources.register_type<text_config>("scenes/shared", "tavl");
  resources.parse_resources(&modules);

  const auto id = demiurg::absolute_resource_path("scenes/intro/scene", "../shared/player.v2");
  CHECK(id == "scenes/shared/player.v2");
  const auto config = resources.handle(id);
  REQUIRE(config.get<text_config>() != nullptr);
  demiurg::synchronous_loader loader;
  loader.load(config.get<text_config>());
  CHECK(resources.require<text_config>(id, "player settings").text == "speed = 5\n");

  fs::remove_all(root);
}

TEST_CASE("resource_system does not instantiate shadowed module resources [demiurg]") {
  namespace fs = std::filesystem;

  const auto root = fs::temp_directory_path() / "devils_engine_demiurg_shadow_test";
  fs::remove_all(root);
  fs::create_directories(root / "high" / "textures");
  fs::create_directories(root / "low" / "textures");

  {
    std::ofstream(root / "high" / "textures" / "grass.png").put('h');
    std::ofstream(root / "high" / "textures" / "grass.meta").put('m');
    std::ofstream(root / "low" / "textures" / "grass.png").put('l');
  }

  demiurg::module_system modules((root.generic_string() + "/"));
  modules.load_modules({demiurg::module_system::list_entry{"high/", "", ""},
                        demiurg::module_system::list_entry{"low/", "", ""}});

  size_t destroyed = 0;
  demiurg::resource_system resources;
  resources.register_type<manifest_test_resource>("textures", "png,meta", std::ref(destroyed));
  resources.parse_resources(&modules);

  auto* grass = resources.get("textures/grass");
  REQUIRE(grass != nullptr);
  CHECK(resources.resources_count() == 1);
  CHECK(resources.all_resources_count() == 2);
  CHECK(grass->path == "textures/grass.png");
  REQUIRE(grass->module != nullptr);
  CHECK(grass->module->path().find("/high/") != std::string_view::npos);
  CHECK(grass->module_name == "high");

  auto* supplementary = grass->supplementary_next(grass);
  REQUIRE(supplementary != nullptr);
  CHECK(supplementary->path == "textures/grass.meta");
  CHECK(supplementary->module == grass->module);
  CHECK(supplementary->supplementary_next(grass) == nullptr);

  resources.clear();
  CHECK(destroyed == 2);
  CHECK(resources.all_resources_count() == 0);
  std::vector<manifest_test_resource*> by_type;
  CHECK(resources.filter_typed("textures", by_type) == 0);

  resources.parse_resources(&modules);
  CHECK(resources.filter_typed("textures", by_type) == 2);

  fs::remove_all(root);
}

TEST_CASE("module_system exports canonical ordered module fingerprints [demiurg]") {
  namespace fs = std::filesystem;

  const auto root = fs::temp_directory_path() / "devils_engine_demiurg_module_fingerprint_test";
  const auto relocated = fs::temp_directory_path() / "devils_engine_demiurg_module_fingerprint_relocated_test";
  fs::remove_all(root);
  fs::remove_all(relocated);
  fs::create_directories(root / "high" / "textures");
  fs::create_directories(root / "low" / "configs");
  fs::create_directories(relocated / "high" / "textures");
  fs::create_directories(relocated / "low" / "configs");

  std::ofstream(root / "high" / "textures" / "grass.png", std::ios::binary) << "high";
  std::ofstream(root / "low" / "configs" / "world.tavl", std::ios::binary) << "size = 42\n";
  std::ofstream(relocated / "high" / "textures" / "grass.png", std::ios::binary) << "high";
  std::ofstream(relocated / "low" / "configs" / "world.tavl", std::ios::binary) << "size = 42\n";

  const std::vector entries{
    demiurg::module_system::list_entry{"high/", "", ""},
    demiurg::module_system::list_entry{"low/", "", ""},
    demiurg::module_system::list_entry{"missing/", "", ""}};

  demiurg::module_system modules(root.generic_string() + "/");
  modules.load_modules(entries);
  const std::string ordered_fingerprint(modules.fingerprint());
  const auto loaded = modules.loaded_modules();
  REQUIRE(loaded.size() == 2);
  CHECK(loaded[0].id == "high");
  CHECK(loaded[0].source == "high/");
  CHECK(loaded[0].kind == demiurg::module_system::module_kind::directory);
  CHECK(loaded[0].priority == 0);
  CHECK(loaded[0].fingerprint.size() == 64);
  CHECK(loaded[1].id == "low");
  CHECK(loaded[1].priority == 1);
  CHECK(ordered_fingerprint.size() == 64);

  demiurg::module_system relocated_modules(relocated.generic_string() + "/");
  relocated_modules.load_modules(entries);
  REQUIRE(relocated_modules.loaded_modules().size() == 2);
  CHECK(relocated_modules.loaded_modules()[0].fingerprint == loaded[0].fingerprint);
  CHECK(relocated_modules.loaded_modules()[1].fingerprint == loaded[1].fingerprint);
  CHECK(relocated_modules.fingerprint() == ordered_fingerprint);

  demiurg::module_system reversed(root.generic_string() + "/");
  reversed.load_modules({entries[1], entries[0]});
  REQUIRE(reversed.loaded_modules().size() == 2);
  CHECK(reversed.loaded_modules()[0].id == "low");
  CHECK(reversed.loaded_modules()[1].id == "high");
  CHECK(reversed.fingerprint() != ordered_fingerprint);

  std::ofstream(root / "high" / "textures" / "grass.png", std::ios::binary | std::ios::trunc) << "changed";
  demiurg::module_system changed(root.generic_string() + "/");
  changed.load_modules({entries[0], entries[1]});
  REQUIRE(changed.loaded_modules().size() == 2);
  CHECK(changed.loaded_modules()[0].fingerprint != loaded[0].fingerprint);
  CHECK(changed.loaded_modules()[1].fingerprint == loaded[1].fingerprint);
  CHECK(changed.fingerprint() != ordered_fingerprint);

  fs::remove_all(root);
  fs::remove_all(relocated);
}

TEST_CASE("resource_system expands tavl list resources and aliases indices [demiurg]") {
  namespace fs = std::filesystem;

  const auto root = fs::temp_directory_path() / "devils_engine_demiurg_list_test";
  fs::remove_all(root);
  fs::create_directories(root / "core" / "configs");

  {
    std::ofstream out(root / "core" / "configs" / "abc.tavl");
    out << "name = abc1\n";
    out << "data = 123\n";
    out << "//---\n";
    out << "name = abc2\n";
    out << "data = 456\n";
  }

  demiurg::module_system modules((root.generic_string() + "/"));
  modules.load_modules({demiurg::module_system::list_entry{"core/", "", ""}});

  demiurg::resource_system resources;
  resources.register_type<list_test_resource>("configs", "tavl");
  resources.parse_resources(&modules);

  auto* abc1 = resources.get<list_test_resource>("configs/abc:abc1");
  auto* abc2 = resources.get<list_test_resource>("configs/abc:abc2");
  REQUIRE(abc1 != nullptr);
  REQUIRE(abc2 != nullptr);
  CHECK(resources.get("configs/abc:0") == abc1);
  CHECK(resources.get("configs/abc:1") == abc2);
  CHECK(resources.get("configs/abc") == nullptr);
  CHECK(resources.resources_count() == 2);
  CHECK(resources.all_resources_count() == 2);

  CHECK(abc1->path == "configs/abc.tavl");
  CHECK(abc1->id == "configs/abc:abc1");
  CHECK(abc1->ext == "tavl");
  CHECK(abc1->is_list_entry());
  CHECK(abc1->list_index == 0);
  CHECK(abc1->list_start_line == 1);
  CHECK(abc1->list_name == "abc1");
  CHECK(abc1->list_section.find("data = 123") != std::string::npos);

  CHECK(abc2->list_index == 1);
  CHECK(abc2->list_start_line == 4);
  CHECK(abc2->list_name == "abc2");
  CHECK(abc2->list_section.find("data = 456") != std::string::npos);

  fs::remove_all(root);
}

// Отделитель с заголовком (`//--- имя документа`) — обычная запись в конфигах проекта, и весь этот
// текст для tavl комментарий. Пока остаток строки оставался в секции, он становился её ПЕРВЫМ
// значением, и документ читался не тем обходом — молча, без единой диагностики.
// Отделитель — это СТРОКА. Файл, который лишь УПОМИНАЕТ его в комментарии, документом-списком не
// является: иначе текст про формат резал бы файл, который сам этот формат не использует.
TEST_CASE("resource_system does not split a file that only mentions the separator [demiurg]") {
  namespace fs = std::filesystem;

  const auto root = fs::temp_directory_path() / "devils_engine_demiurg_mention_test";
  fs::remove_all(root);
  fs::create_directories(root / "core" / "configs");

  {
    std::ofstream out(root / "core" / "configs" / "abc.tavl");
    out << "// в этом файле нет отделителей `//---`, о них здесь только написано\n";
    out << "name = abc1\n";
    out << "data = 123\n";
  }

  demiurg::module_system modules((root.generic_string() + "/"));
  modules.load_modules({demiurg::module_system::list_entry{"core/", "", ""}});

  demiurg::resource_system resources;
  resources.register_type<list_test_resource>("configs", "tavl");
  resources.parse_resources(&modules);

  CHECK(resources.get("configs/abc") != nullptr);
  CHECK(resources.get("configs/abc:abc1") == nullptr);
  CHECK(resources.resources_count() == 1);

  fs::remove_all(root);
}

TEST_CASE("resource_system keeps the title of a //--- separator out of the section [demiurg]") {
  namespace fs = std::filesystem;

  const auto root = fs::temp_directory_path() / "devils_engine_demiurg_titled_separator_test";
  fs::remove_all(root);
  fs::create_directories(root / "core" / "configs");

  {
    std::ofstream out(root / "core" / "configs" / "abc.tavl");
    out << "//--- первый документ\n";
    out << "name = abc1\n";
    out << "data = 123\n";
    out << "//--- второй документ\n";
    out << "name = abc2\n";
    out << "data = 456\n";
  }

  demiurg::module_system modules((root.generic_string() + "/"));
  modules.load_modules({demiurg::module_system::list_entry{"core/", "", ""}});

  demiurg::resource_system resources;
  resources.register_type<list_test_resource>("configs", "tavl");
  resources.parse_resources(&modules);

  auto* abc1 = resources.get<list_test_resource>("configs/abc:abc1");
  auto* abc2 = resources.get<list_test_resource>("configs/abc:abc2");
  REQUIRE(abc1 != nullptr);
  REQUIRE(abc2 != nullptr);

  CHECK(abc1->list_section.starts_with("name = abc1"));
  CHECK(abc2->list_section.starts_with("name = abc2"));
  CHECK(abc1->list_start_line == 2);
  CHECK(abc2->list_start_line == 5);

  // Смещение и размер обязаны указывать на тот же текст: по ним секция перечитывается из модуля,
  // когда list_section уже сброшен.
  const std::string full = abc2->module->load_text(abc2->path);
  CHECK(full.substr(abc2->list_offset, abc2->list_size) == abc2->list_section);

  fs::remove_all(root);
}

TEST_CASE("resource_system resolves stable resource handles by hashed logical id [demiurg]") {
  namespace fs = std::filesystem;

  const auto root = fs::temp_directory_path() / "devils_engine_demiurg_handle_test";
  fs::remove_all(root);
  fs::create_directories(root / "core" / "configs");

  {
    std::ofstream out(root / "core" / "configs" / "abc.tavl");
    out << "name = abc1\n";
    out << "data = 123\n";
    out << "//---\n";
    out << "name = abc2\n";
    out << "data = 456\n";
  }

  demiurg::module_system modules((root.generic_string() + "/"));
  modules.load_modules({demiurg::module_system::list_entry{"core/", "", ""}});

  demiurg::resource_system resources;
  resources.register_type<list_test_resource>("configs", "tavl");
  resources.parse_resources(&modules);

  const auto abc1_handle = resources.handle("configs/abc:abc1");
  const auto abc1_alias_handle = resources.handle("configs/abc:0");
  const auto missing_handle = resources.handle("configs/abc:missing");

  auto* abc1 = resources.get<list_test_resource>("configs/abc:abc1");
  REQUIRE(abc1 != nullptr);
  CHECK(abc1_handle.get() == abc1);
  CHECK(abc1_handle.get<list_test_resource>() == abc1);
  CHECK(abc1_alias_handle.get() == abc1);
  CHECK_FALSE(missing_handle);
  CHECK(resources.get(demiurg::resource_system::resource_hash("configs/abc:abc1")) == abc1);
  CHECK(resources.get(demiurg::resource_system::resource_hash("configs/abc:0")) == abc1);
  CHECK(resources.get(utils::invalid_id) == nullptr);

  resources.clear();
  CHECK(abc1_handle.get() == nullptr);

  resources.parse_resources(&modules);
  auto* abc1_again = resources.get<list_test_resource>("configs/abc:abc1");
  REQUIRE(abc1_again != nullptr);
  CHECK(abc1_handle.get() == abc1_again);
  CHECK(abc1_alias_handle.get() == abc1_again);

  fs::remove_all(root);
}

TEST_CASE("resource_system publishes typed subresources with an owner dependency [demiurg][example]") {
  namespace fs = std::filesystem;
  const auto root = fs::temp_directory_path() / "devils_engine_demiurg_subresource_test";
  fs::create_directories(root / "core" / "configs");
  std::ofstream(root / "core" / "configs" / "model.tavl") << "name = model\n";

  demiurg::module_system modules(root.generic_string() + "/");
  modules.load_modules({demiurg::module_system::list_entry{"core/", "", ""}});
  demiurg::resource_system resources;
  resources.register_type<cpu_ready_resource>("configs", "tavl");
  resources.register_type<cpu_ready_resource>("parts", "");
  resources.parse_resources(&modules);

  const auto part_handle = resources.handle("configs/model:animations/Idle");
  auto* owner = resources.get<cpu_ready_resource>("configs/model");
  REQUIRE(owner != nullptr);
  auto& part = resources.publish_subresource(*owner, "animations/Idle", "parts");
  CHECK(part_handle.get<cpu_ready_resource>() == &part);
  CHECK(part_handle.get<list_test_resource>() == nullptr);
  CHECK(resources.get("configs/model:animations/Idle") == &part);
  REQUIRE(part.dependencies.size() == 1);
  CHECK(part.dependencies.front() == owner);
  CHECK_FALSE(owner->usable());

  demiurg::synchronous_loader loader;
  loader.load(&part);
  CHECK(owner->usable());
  CHECK(owner->load_count == 1);
  CHECK(part.usable());

  resources.parse_resources(&modules);
  CHECK_FALSE(part_handle);
  auto* new_owner = resources.get<cpu_ready_resource>("configs/model");
  REQUIRE(new_owner != nullptr);
  auto& new_part = resources.publish_subresource(*new_owner, "animations/Idle", "parts");
  CHECK(part_handle.get() == &new_part);
  fs::remove_all(root);
}

TEST_CASE("resource_system applies tavl list partial overrides by name without moving index aliases [demiurg]") {
  namespace fs = std::filesystem;

  const auto root = fs::temp_directory_path() / "devils_engine_demiurg_list_override_test";
  fs::remove_all(root);
  fs::create_directories(root / "high" / "configs");
  fs::create_directories(root / "low" / "configs");

  {
    std::ofstream out(root / "low" / "configs" / "abc.tavl");
    out << "name = abc1\n";
    out << "data = 123\n";
    out << "//---\n";
    out << "name = abc2\n";
    out << "data = 456\n";
  }

  {
    std::ofstream out(root / "high" / "configs" / "abc.tavl");
    out << "name = abc2\n";
    out << "data = 999\n";
    out << "//---\n";
  }

  demiurg::module_system modules((root.generic_string() + "/"));
  modules.load_modules({demiurg::module_system::list_entry{"high/", "", ""},
                        demiurg::module_system::list_entry{"low/", "", ""}});

  demiurg::resource_system resources;
  resources.register_type<list_test_resource>("configs", "tavl");
  resources.parse_resources(&modules);

  auto* abc1 = resources.get<list_test_resource>("configs/abc:abc1");
  auto* abc2 = resources.get<list_test_resource>("configs/abc:abc2");
  REQUIRE(abc1 != nullptr);
  REQUIRE(abc2 != nullptr);

  CHECK(resources.get("configs/abc:0") == abc1);
  CHECK(resources.get("configs/abc:1") == abc2);
  CHECK(abc1->module->path().find("/low/") != std::string_view::npos);
  CHECK(abc2->module->path().find("/high/") != std::string_view::npos);
  CHECK(abc2->list_index == 1);
  CHECK(abc2->list_start_line == 1);
  CHECK(abc2->list_name == "abc2");
  CHECK(abc2->list_section.find("data = 999") != std::string::npos);
  CHECK(resources.resources_count() == 2);
  CHECK(resources.all_resources_count() == 2);

  fs::remove_all(root);
}

TEST_CASE("resource_system uses empty tavl list sections as index holes [demiurg]") {
  namespace fs = std::filesystem;

  const auto root = fs::temp_directory_path() / "devils_engine_demiurg_list_holes_test";
  fs::remove_all(root);
  fs::create_directories(root / "high" / "configs");
  fs::create_directories(root / "low" / "configs");

  {
    std::ofstream out(root / "low" / "configs" / "abc.tavl");
    out << "data = 111\n";
    out << "//---\n";
    out << "data = 222\n";
    out << "//---\n";
    out << "data = 333\n";
  }

  {
    std::ofstream out(root / "high" / "configs" / "abc.tavl");
    out << "//---\n";
    out << "//---\n";
    out << "data = 999\n";
  }

  demiurg::module_system modules((root.generic_string() + "/"));
  modules.load_modules({demiurg::module_system::list_entry{"high/", "", ""},
                        demiurg::module_system::list_entry{"low/", "", ""}});

  demiurg::resource_system resources;
  resources.register_type<list_test_resource>("configs", "tavl");
  resources.parse_resources(&modules);

  auto* abc0 = resources.get<list_test_resource>("configs/abc:0");
  auto* abc1 = resources.get<list_test_resource>("configs/abc:1");
  auto* abc2 = resources.get<list_test_resource>("configs/abc:2");
  REQUIRE(abc0 != nullptr);
  REQUIRE(abc1 != nullptr);
  REQUIRE(abc2 != nullptr);

  CHECK(abc0->module->path().find("/low/") != std::string_view::npos);
  CHECK(abc1->module->path().find("/low/") != std::string_view::npos);
  CHECK(abc2->module->path().find("/high/") != std::string_view::npos);
  CHECK(abc2->list_index == 2);
  CHECK(abc2->list_start_line == 3);
  CHECK(abc2->list_name.empty());
  CHECK(abc2->list_section.find("data = 999") != std::string::npos);
  CHECK(resources.get("configs/abc") == nullptr);
  CHECK(resources.resources_count() == 3);
  CHECK(resources.all_resources_count() == 3);

  fs::remove_all(root);
}

TEST_CASE("resource_system treats all-empty tavl list as list file without base resource [demiurg]") {
  namespace fs = std::filesystem;

  const auto root = fs::temp_directory_path() / "devils_engine_demiurg_empty_list_test";
  fs::remove_all(root);
  fs::create_directories(root / "core" / "configs");

  {
    std::ofstream out(root / "core" / "configs" / "abc.tavl");
    out << "//---\n";
    out << "//---\n";
    out << "//---\n";
  }

  demiurg::module_system modules((root.generic_string() + "/"));
  modules.load_modules({demiurg::module_system::list_entry{"core/", "", ""}});

  demiurg::resource_system resources;
  resources.register_type<list_test_resource>("configs", "tavl");
  resources.parse_resources(&modules);

  CHECK(resources.get("configs/abc") == nullptr);
  CHECK(resources.get("configs/abc:0") == nullptr);
  CHECK(resources.resources_count() == 0);
  CHECK(resources.all_resources_count() == 0);

  fs::remove_all(root);
}

TEST_CASE("resource_loader keeps pipeline GPU commit as render-owned external step [demiurg]") {
  staged_pipeline_resource pipeline;
  demiurg::resource_loader loader;
  std::vector<demiurg::resource_loader::external_job> jobs;

  loader.request(&pipeline, pipeline.final_state());

  CHECK(loader.update(jobs) == 1);
  CHECK(jobs.empty());
  CHECK(pipeline.state() == 1);
  CHECK(pipeline.read_config_count == 1);
  CHECK(pipeline.compile_cpu_count == 0);
  CHECK(pipeline.commit_gpu_count == 0);

  CHECK(loader.update(jobs) == 1);
  CHECK(jobs.empty());
  CHECK(pipeline.state() == 2);
  CHECK(pipeline.compile_cpu_count == 1);
  CHECK(pipeline.commit_gpu_count == 0);

  CHECK(loader.update(jobs) == 1);
  REQUIRE(jobs.size() == 1);
  CHECK(jobs[0].res == &pipeline);
  CHECK(jobs[0].load);
  CHECK(pipeline.state() == 2);
  CHECK(pipeline.commit_gpu_count == 0);

  jobs.clear();
  CHECK(loader.update(jobs) == 1);
  CHECK(jobs.empty());
  CHECK(pipeline.state() == 2);

  pipeline.render_commit();
  CHECK(pipeline.state() == 3);
  CHECK(pipeline.commit_gpu_count == 1);
  loader.external_done(&pipeline);

  CHECK(loader.update(jobs) == 0);
  CHECK(jobs.empty());
  CHECK(loader.pending_count() == 0);
}

TEST_CASE("resource_interface can unload hot resources directly to cold [demiurg]") {
  direct_cold_unload_resource res;

  res.load(utils::safe_handle_t{});
  res.load(utils::safe_handle_t{});
  REQUIRE(res.state() == demiurg::state::hot);
  CHECK(res.load_cold_count == 1);
  CHECK(res.load_warm_count == 1);

  res.unload(utils::safe_handle_t{});
  CHECK(res.state() == demiurg::state::cold);
  CHECK(res.unload_hot_count == 1);
  CHECK(res.unload_warm_count == 1);

  res.load(utils::safe_handle_t{});
  CHECK(res.state() == demiurg::state::warm);
  CHECK(res.load_cold_count == 2);
}

TEST_CASE("resource_loader waits for dependencies before CPU-heavy pipeline prepare [demiurg]") {
  cpu_ready_resource shader_source;
  staged_pipeline_resource pipeline;
  pipeline.add_dependency(&shader_source);

  demiurg::resource_loader loader;
  std::vector<demiurg::resource_loader::external_job> jobs;

  loader.request(&pipeline, pipeline.final_state());

  CHECK(loader.update(jobs) == 2);
  CHECK(jobs.empty());
  CHECK(shader_source.usable());
  CHECK(shader_source.load_count == 1);
  CHECK(pipeline.state() == 0);
  CHECK(pipeline.read_config_count == 0);
  CHECK(pipeline.compile_cpu_count == 0);

  CHECK(loader.update(jobs) == 1);
  CHECK(jobs.empty());
  CHECK(pipeline.state() == 1);
  CHECK(pipeline.read_config_count == 1);

  CHECK(loader.update(jobs) == 1);
  CHECK(jobs.empty());
  CHECK(pipeline.state() == 2);
  CHECK(pipeline.compile_cpu_count == 1);
}

TEST_CASE("a dependency cycle refuses the whole request and names the chain [demiurg]") {
  cpu_ready_resource first;
  cpu_ready_resource second;
  staged_pipeline_resource queued;
  first.id = "test/first";
  second.id = "test/second";
  first.add_dependency(&queued);
  first.add_dependency(&second);
  second.add_dependency(&first);

  demiurg::resource_loader loader;
  loader.request(&queued, 1);
  CHECK_THROWS_WITH_AS(loader.request(&first, first.final_state()),
                      doctest::Contains("test/first -> test/second -> test/first"), utils::critical_error);
  CHECK(loader.pending_count() == 1);
  std::vector<demiurg::resource_loader::external_job> jobs;
  CHECK(loader.update(jobs) == 1);
  CHECK(loader.update(jobs) == 0);
  CHECK(jobs.empty());
  CHECK(queued.state() == 1); // the rejected request did not promote the queued dependency
  CHECK(first.load_count == 0);
  CHECK(second.load_count == 0);

  first.dependencies = {&second};
  second.dependencies.clear();
  loader.request(&first, first.final_state());
  CHECK(loader.update(jobs) == 2);
  CHECK(loader.update(jobs) == 1);
  CHECK(loader.update(jobs) == 0);
  CHECK(first.usable());
  CHECK(second.usable());

  cpu_ready_resource self;
  self.id = "test/self";
  self.add_dependency(&self);
  demiurg::synchronous_loader synchronous;
  CHECK_THROWS_WITH_AS(synchronous.load(&self), doctest::Contains("test/self -> test/self"), utils::critical_error);
}

TEST_CASE("synchronous_loader settles CPU steps and dependencies on the caller [demiurg]") {
  cpu_ready_resource shader_source;
  staged_pipeline_resource pipeline;
  pipeline.add_dependency(&shader_source);

  demiurg::synchronous_loader loader;
  loader.load(&pipeline, 2); // до первой внешней ступени
  CHECK(shader_source.usable());
  CHECK(pipeline.state() == 2);
  CHECK(pipeline.compile_cpu_count == 1);
  CHECK(pipeline.commit_gpu_count == 0);

  // Внешнего шага у безпоточного контекста нет: просить final у ресурса с GPU-ступенью — ошибка.
  CHECK_THROWS_AS(loader.load(&pipeline), utils::critical_error);
  CHECK(pipeline.commit_gpu_count == 0);
}

TEST_CASE("resource_system::directory selects by id prefix, not substring [demiurg]") {
  namespace fs = std::filesystem;

  const auto root = fs::temp_directory_path() / "devils_engine_demiurg_directory_test";
  fs::remove_all(root);
  fs::create_directories(root / "core" / "fsm");
  fs::create_directories(root / "core" / "goap");
  for (const auto* file : {"fsm/actor.tavl", "fsm/prey.tavl", "goap/fsm_like.tavl"}) {
    std::ofstream out(root / "core" / file);
    out << "name = x\n";
  }

  demiurg::module_system modules((root.generic_string() + "/"));
  modules.load_modules({demiurg::module_system::list_entry{"core/", "", ""}});
  demiurg::resource_system resources;
  resources.register_type<cpu_ready_resource>("fsm", "tavl");
  resources.register_type<list_test_resource>("goap", "tavl");
  resources.parse_resources(&modules);

  std::vector<demiurg::resource_interface*> fsm;
  CHECK(resources.directory<demiurg::resource_interface>("fsm/", fsm) == 2);
  REQUIRE(fsm.size() == 2);
  CHECK(fsm[0]->id == "fsm/actor");
  CHECK(fsm[1]->id == "fsm/prey");
  std::vector<demiurg::resource_interface*> substring;
  CHECK(resources.filter<demiurg::resource_interface>("fsm", substring) == 3); // filter — подстрока
  std::vector<list_test_resource*> typed;
  CHECK(resources.directory<list_test_resource>("fsm/", typed) == 0); // чужой тип пропущен

  std::vector<demiurg::resource_interface*> no_slash;
  CHECK(resources.directory<demiurg::resource_interface>("fsm", no_slash) == 2); // тот же каталог
  std::vector<demiurg::resource_interface*> partial;
  CHECK(resources.directory<demiurg::resource_interface>("fs", partial) == 0); // не префикс имени
  CHECK(demiurg::resource_system::in_directory("fsm/actor", "fsm"));
  CHECK_FALSE(demiurg::resource_system::in_directory("fsmx/actor", "fsm"));
  CHECK(demiurg::resource_system::name_in_directory("goap/fsm_like", "goap") == "fsm_like");
  CHECK(demiurg::resource_system::name_in_directory("goap/fsm_like", "goap/") == "fsm_like");
  CHECK(demiurg::resource_system::name_in_directory("goap/fsm_like", "fsm") == "goap/fsm_like");

  // require<T>: ресурс не грузится сам — неготовый, отсутствующий и чужого типа отказывают.
  CHECK_THROWS_AS(resources.require<cpu_ready_resource>("fsm/actor", "test FSM"), utils::critical_error);
  CHECK_THROWS_AS(resources.require<cpu_ready_resource>("fsm/missing", "test FSM"), utils::critical_error);
  CHECK_THROWS_AS(resources.require<cpu_ready_resource>("goap/fsm_like", "test FSM"), utils::critical_error);

  demiurg::synchronous_loader loader;
  CHECK(loader.load_directory(resources, "fsm/") == 2);
  CHECK(fsm[0]->usable());
  CHECK(fsm[1]->usable());
  CHECK(&resources.require<cpu_ready_resource>("fsm/actor", "test FSM") == fsm[0]);
  CHECK(loader.load_directory(resources, "missing/") == 0);

  fs::remove_all(root);
}
