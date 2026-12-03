#include "devils_engine/utils/log.h"
#include "devils_engine/utils/print.h"
#include "devils_engine/utils/core.h"

#include <algorithm>
#include <memory>
#include "resource_path.h"
#include "resource_system.h"
#include "zip_module.h"

#include <miniz.h>

namespace devils_engine {
namespace demiurg {
zip_module::zip_module(std::string root, std::string name, const zip_limits limits) noexcept
  : module_interface(std::move(root)), native_handle(nullptr), module_name(std::move(name)), limits(limits) {}

zip_module::~zip_module() noexcept {
  close();
}

std::string_view zip_module::name() const {
  return module_name;
}

// ZIP читает miniz: методы store и deflate. Архив со сжатием другим методом (zstd, bzip2, lzma)
// открывается, но такая запись отказывает при чтении с названием метода. Модули для раздачи пакуются
// без сжатия (store, стабильный порядок файлов): содержимое и так сжато (KTX2, opus), а Steam сжимает
// и раздаёт обновления сам.
namespace {
mz_zip_archive* archive_of(void* handle) noexcept {
  return static_cast<mz_zip_archive*>(handle);
}
const char* zip_error(mz_zip_archive* zip) noexcept {
  return mz_zip_get_error_string(mz_zip_get_last_error(zip));
}

void discard_archive(mz_zip_archive* zip) noexcept {
  if (zip->m_pState != nullptr) mz_zip_reader_end(zip);
  delete zip;
}

mz_zip_archive_file_stat entry_info(mz_zip_archive* zip, const mz_uint index, const std::string& archive) {
  mz_zip_archive_file_stat info{};
  if (!mz_zip_reader_file_stat(zip, index, &info)) {
    utils::error{}("Could not inspect entry {} in archive '{}': {}", index, archive, zip_error(zip));
  }
  return info;
}

void check_entry_size(const mz_zip_archive_file_stat& info, const std::string& archive, const uint64_t limit) {
  if (info.m_uncomp_size > limit) {
    utils::error{}("Entry '{}' in archive '{}' declares {} uncompressed bytes, entry limit is {}",
                   info.m_filename, archive, info.m_uncomp_size, limit);
  }
}
} // namespace

void zip_module::open() {
  if (native_handle != nullptr) utils::error{}("Archive '{}' is already open", _path);
  std::unique_ptr<mz_zip_archive, decltype(&discard_archive)> zip(new mz_zip_archive{}, &discard_archive);
  if (!mz_zip_reader_init_file(zip.get(), _path.c_str(), 0)) {
    utils::error{}("Could not open archive '{}': {}", _path, zip_error(zip.get()));
  }
  uint64_t total_bytes = 0;
  const auto count = mz_zip_reader_get_num_files(zip.get());
  for (mz_uint index = 0; index < count; ++index) {
    const auto info = entry_info(zip.get(), index, _path);
    check_entry_size(info, _path, limits.max_entry_bytes);
    if (info.m_uncomp_size > limits.max_archive_bytes - total_bytes) {
      utils::error{}("Archive '{}' exceeds the uncompressed byte limit {} at entry '{}' ({} bytes already counted, entry declares {} bytes)",
                     _path, limits.max_archive_bytes, info.m_filename, total_bytes, info.m_uncomp_size);
    }
    total_bytes += info.m_uncomp_size;
  }
  native_handle = zip.release();
}
void zip_module::close() {
  if (native_handle == nullptr) {
    return;
  }
  auto* zip = archive_of(native_handle);
  native_handle = nullptr;
  const bool ok = mz_zip_reader_end(zip);
  const std::string reason = ok ? std::string() : zip_error(zip);
  delete zip;
  if (!ok) {
    utils::error{}("Could not close archive '{}': {}", _path, reason);
  }
}

bool zip_module::is_openned() const {
  return native_handle != nullptr;
}

void zip_module::resources_list(std::vector<resource_candidate>& out, const uint32_t module_priority) const {
  auto* zip = archive_of(native_handle);
  if (zip == nullptr) utils::error{}("Archive '{}' is not open while listing it", _path);
  const mz_uint count = mz_zip_reader_get_num_files(zip);
  for (mz_uint index = 0; index < count; ++index) {
    if (mz_zip_reader_is_file_a_directory(zip, index)) {
      continue;
    }
    const auto info = entry_info(zip, index, _path);

    std::string file_path = info.m_filename;
    const auto [id, ext] = split_resource_file_path(file_path);
    std::string id_str(id);
    std::string ext_str(ext);

    resource_candidate candidate{
      std::move(file_path),
      std::move(id_str),
      std::move(ext_str),
      {},
      {},
      {},
      module_name,
      this,
      static_cast<size_t>(info.m_uncomp_size),
      module_priority};

    if (candidate.ext == "tavl") {
      std::string content;
      load_text(candidate.path, content);
      if (append_tavl_list_candidates(out, candidate, content)) {
        continue;
      }
    }

    out.push_back(std::move(candidate));
  }
}

namespace {

// Одна проверенная граница для всех контейнеров: метод сжатия, объявленный размер, CRC (miniz
// сверяет его при распаковке).
template <typename Container>
void read_entry(void* handle, const std::string& archive, const std::string& path,
                const uint64_t entry_limit, Container& output) {
  auto* zip = archive_of(handle);
  if (zip == nullptr) utils::error{}("Archive '{}' is not open while reading entry '{}'", archive, path);
  const int index = mz_zip_reader_locate_file(zip, path.c_str(), nullptr, MZ_ZIP_FLAG_CASE_SENSITIVE);
  if (index < 0) utils::error{}("Could not locate entry '{}' in archive '{}': {}", path, archive, zip_error(zip));
  const auto info = entry_info(zip, mz_uint(index), archive);
  check_entry_size(info, archive, entry_limit);
  if (info.m_method != 0 && info.m_method != MZ_DEFLATED) {
    utils::error{}("Entry '{}' in archive '{}' is compressed with ZIP method {}; only store (0) and deflate (8) are read",
                   path, archive, info.m_method);
  }
  if (info.m_is_encrypted) utils::error{}("Entry '{}' in archive '{}' is encrypted", path, archive);
  if (info.m_uncomp_size > output.max_size()) {
    utils::error{}("Entry '{}' in archive '{}' declares {} bytes, container limit {}", path, archive, info.m_uncomp_size, output.max_size());
  }
  output.resize(static_cast<size_t>(info.m_uncomp_size));
  if (output.empty()) {
    return;
  }
  if (!mz_zip_reader_extract_to_mem(zip, mz_uint(index), output.data(), output.size(), 0)) {
    utils::error{}("Could not read entry '{}' in archive '{}': {}", path, archive, zip_error(zip));
  }
}

} // namespace

void zip_module::load_binary(const std::string& path, std::vector<uint8_t>& mem) const {
  read_entry(native_handle, _path, path, limits.max_entry_bytes, mem);
}

void zip_module::load_binary(const std::string& path, std::vector<char>& mem) const {
  read_entry(native_handle, _path, path, limits.max_entry_bytes, mem);
}

void zip_module::load_text(const std::string& path, std::string& mem) const {
  read_entry(native_handle, _path, path, limits.max_entry_bytes, mem);
}
} // namespace demiurg
} // namespace devils_engine
