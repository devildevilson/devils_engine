#ifndef DEVILS_ENGINE_DEMIURG_ZIP_MODULE_H
#define DEVILS_ENGINE_DEMIURG_ZIP_MODULE_H

#include <string_view>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "module_interface.h"

namespace devils_engine {
namespace demiurg {

struct zip_limits {
  uint64_t max_entry_bytes = uint64_t{256} * 1024 * 1024;
  uint64_t max_archive_bytes = uint64_t{1} * 1024 * 1024 * 1024; // sum of uncompressed entry sizes
};

class zip_module : public module_interface {
public:
  zip_module(std::string root, std::string name, zip_limits limits = {}) noexcept;
  ~zip_module() noexcept;

  std::string_view name() const;

  void open() override;
  void close() override;
  bool is_openned() const override;
  // просто пройдем все файлики в папке и добавим их в список
  void resources_list(std::vector<resource_candidate>& out, uint32_t module_priority) const override;
  void load_binary(const std::string& path, std::vector<uint8_t>& mem) const override;
  void load_binary(const std::string& path, std::vector<char>& mem) const override;
  void load_text(const std::string& path, std::string& mem) const override;

private:
  void* native_handle;
  std::string module_name;
  zip_limits limits;
};
} // namespace demiurg
} // namespace devils_engine

#endif
