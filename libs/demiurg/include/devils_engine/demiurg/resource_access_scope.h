#ifndef DEVILS_ENGINE_DEMIURG_RESOURCE_ACCESS_SCOPE_H
#define DEVILS_ENGINE_DEMIURG_RESOURCE_ACCESS_SCOPE_H

#include <algorithm>
#include <memory>
#include <vector>

#include "devils_engine/demiurg/resource_system.h"

// Allowlist видимых ресурсов: скрипт/загрузчик может получать handles, читать usable()/state() и
// перечислять только разрешённые ресурсы, но не запускать load/unload. Чистая структура над
// demiurg::resource_handle — БЕЗ зависимости от lua (её используют и loading-контракт, и lua-биндинги).

namespace devils_engine {
namespace demiurg {

class resource_access_scope {
public:
  void grant(const resource_handle handle) {
    if (handle.get() == nullptr || contains(handle)) {
      return;
    }
    handles_.push_back(handle);
  }

  void clear() {
    handles_.clear();
  }

  bool contains(const resource_handle handle) const noexcept {
    return std::find_if(handles_.begin(), handles_.end(), [handle](const resource_handle cur) {
             return cur.system == handle.system && cur.hash == handle.hash;
           }) != handles_.end();
  }

private:
  std::vector<resource_handle> handles_;
};

// Без allowlist видно всё.
inline bool resource_is_visible(const std::shared_ptr<const resource_access_scope>& scope,
                                const resource_handle handle) noexcept {
  return scope == nullptr || scope->contains(handle);
}

} // namespace demiurg
} // namespace devils_engine

#endif
