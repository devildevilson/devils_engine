#include "devils_engine/playground/resource_session.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>

#include <miniz.h>

namespace fs = std::filesystem;

namespace {

struct temporary_modules {
  const fs::path root = fs::temp_directory_path() / ("devils_playground_resources_" +
    std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));

  ~temporary_modules() {
    std::error_code error;
    fs::remove_all(root, error);
  }
};

} // namespace

int main() {
  const temporary_modules fixture;
  const auto shared = fixture.root / "shared" / "resources";
  const auto archive = fixture.root / "local.zip";
  fs::create_directories(shared / "ui");
  std::ofstream(shared / "ui" / "lab.lua") << "return 'shared'";
  std::ofstream(shared / "ui" / "common.lua") << "return 'common'";

  mz_zip_archive zip{};
  if (!mz_zip_writer_init_file(&zip, archive.string().c_str(), 0)) return 1;
  constexpr std::string_view local = "return 'local'";
  constexpr std::string_view config = "//--- settings\n{ value = 5 }\n";
  const bool written = mz_zip_writer_add_mem(&zip, "ui/lab.lua", local.data(), local.size(), 0) &&
    mz_zip_writer_add_mem(&zip, "settings/test.tavl", config.data(), config.size(), 0) &&
    mz_zip_writer_finalize_archive(&zip);
  const bool closed = mz_zip_writer_end(&zip);
  if (!written || !closed) return 1;

  devils_engine::playground::resource_session session(archive);
  session.register_text("ui", "lua");
  session.register_text("settings");
  session.parse({archive, shared});
  if (session.text("ui/lab") != local || session.text("ui/common") != "return 'common'" ||
      session.text("settings/test:1") != "{ value = 5 }") {
    std::cerr << "Playground resource lookup changed module precedence or TAVL sections\n";
    return 1;
  }
  return 0;
}
