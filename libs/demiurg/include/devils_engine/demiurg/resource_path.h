#ifndef DEVILS_ENGINE_DEMIURG_RESOURCE_PATH_H
#define DEVILS_ENGINE_DEMIURG_RESOURCE_PATH_H

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

namespace devils_engine {
namespace demiurg {

struct resource_file_path {
  std::string_view id;
  std::string_view extension;
};

// A module file supplies one format suffix. Dots in directories and in the stem belong to the id.
inline resource_file_path split_resource_file_path(const std::string_view path) {
  const auto filename = path.rfind('/') + 1;
  const auto dot = path.rfind('.');
  if (dot == std::string_view::npos || dot <= filename || dot + 1 == path.size()) return {path, {}};
  return {path.substr(0, dot), path.substr(dot + 1)};
}

// The selector belongs to the file and cannot change its parent directory.
inline std::string resource_parent_path(std::string_view id) {
  id = id.substr(0, id.find(':'));
  const size_t slash = id.rfind('/');
  if (slash == std::string_view::npos) {
    return {};
  }
  return std::string(id.substr(0, slash));
}

// Resolve an authored reference to a module-root ID. A leading slash or an empty owner starts
// at the root. Otherwise start in the owner's directory. The ID can contain dots and a selector.
inline std::string absolute_resource_path(const std::string_view owner, std::string_view path) {
  while (!path.empty() && (path.front() == ' ' || path.front() == '\t' || path.front() == '\n' || path.front() == '\r')) {
    path.remove_prefix(1);
  }
  while (!path.empty() && (path.back() == ' ' || path.back() == '\t' || path.back() == '\n' || path.back() == '\r')) {
    path.remove_suffix(1);
  }
  if (path.empty()) {
    return {};
  }

  const auto colon = path.find(':');
  const auto selector = colon == std::string_view::npos ? std::string_view{} : path.substr(colon);
  std::string p(path.substr(0, colon));
  if (p.empty()) return {};
  std::replace(p.begin(), p.end(), '\\', '/');

  if (p.front() != '/') {
    const std::string parent = resource_parent_path(owner);
    if (!parent.empty()) {
      p = parent + "/" + p;
    }
  }

  std::vector<std::string_view> segments;
  size_t pos = 0;
  while (pos <= p.size()) {
    size_t end = p.find('/', pos);
    if (end == std::string::npos) {
      end = p.size();
    }
    std::string_view segment(p.data() + pos, end - pos);
    pos = end + 1;

    if (segment.empty() || segment == ".") {
      continue;
    }
    if (segment == "..") {
      if (segments.empty()) {
        return {};
      }
      segments.pop_back();
      continue;
    }
    segments.push_back(segment);
  }

  std::string out;
  for (const auto segment : segments) {
    if (!out.empty()) {
      out += '/';
    }
    out += segment;
  }

  if (out.empty()) {
    return {};
  }
  out += selector;
  return out;
}

} // namespace demiurg
} // namespace devils_engine

#endif
