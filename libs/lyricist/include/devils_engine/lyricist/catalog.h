#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace devils_engine::lyricist {

struct resource_source {
  std::string module;
  std::string file;
};

struct translation {
  std::string language;
  std::string key;
  std::string text;
};

struct catalog_layer {
  resource_source source;
  std::vector<translation> translations;
  std::vector<std::string> languages;
};

catalog_layer read_catalog_tavl(resource_source source, const std::string_view text);

enum class good_sign { neither,
                       positive,
                       negative };
enum class tone { neutral,
                  favorable,
                  unfavorable };

struct argument_schema {
  std::string name;
  std::string type; // "text", "integer" or a registered entity type
  good_sign benefit = good_sign::neither;
  bool required_in_translation = true;
};

struct message_schema {
  std::string key;
  std::vector<argument_schema> arguments;
};

struct entity_property {
  std::string name; // empty for the default label
  std::vector<std::string> forms;
};

struct entity_schema {
  std::string type;
  std::vector<entity_property> properties;
};

struct catalog_schema {
  std::vector<message_schema> messages;
  std::vector<entity_schema> entities;
  std::vector<std::string> terms;
};

struct entity_ref {
  std::string type;
  uint64_t id = 0;
};

struct entity_label {
  std::string text;
  std::optional<uint64_t> visible_id;
  std::string icon;
};

// Reads the project's player-visible world. An empty property/form requests the default.
using entity_reader = std::function<entity_label(
  const entity_ref&, std::string_view property, std::string_view form, std::string_view language)>;

using value = std::variant<std::string, int64_t, entity_ref>;

struct text_style {
  bool bold = false;
  bool italic = false;
};

struct fragment {
  std::string text;
  std::string term;
  std::optional<entity_ref> link;
  std::string icon;
  tone number_tone = tone::neutral;
  text_style style;
};

struct message {
  std::string language; // template language
  std::vector<fragment> fragments;
  std::string plain_text() const;
};

enum class message_id : size_t {};
enum class language_id : size_t {};

class catalog {
public:
  // First layer wins at each (language, key). Required keys may also come from loaded content.
  static catalog compile(const catalog_schema& schema, std::span<const catalog_layer> layers,
                         std::string_view fallback, std::span<const std::string_view> required_keys = {});

  std::optional<message_id> find(std::string_view key) const;
  std::optional<language_id> find_language(std::string_view language) const;
  std::span<const argument_schema> arguments(message_id id) const;
  std::vector<std::string_view> fallback_keys(language_id language) const;
  const resource_source& source(language_id language, message_id id) const;

  // Arguments are in schema order. IDs belong to this catalog generation.
  message format(language_id language, message_id id, std::span<const value> values = {},
                 const entity_reader& read_entity = {}) const;

private:
  catalog() = default;

  enum class operation { literal,
                         term,
                         argument };

  struct instruction {
    operation op = operation::literal;
    size_t offset = 0;
    size_t length = 0;
    size_t index = 0;
    size_t property = 0;
    size_t form = 0;
    bool quoted = false;
    text_style style{};
  };

  struct program {
    std::string text;
    std::vector<instruction> code;
    size_t source = 0;
  };

  struct entry {
    std::string key;
    std::vector<argument_schema> arguments;
    std::vector<size_t> entity_types;
  };

  struct language {
    std::string code;
    std::vector<std::optional<program>> slots;
  };

  static program compile_template(const translation& input, const resource_source& source, size_t source_index,
                                  const entry& definition, const catalog_schema& schema);
  const entry& definition(message_id id) const;
  const language& get_language(language_id id) const;
  const program& select(language_id language, message_id id) const;

  std::map<std::string, message_id, std::less<>> keys_;
  std::vector<entry> entries_;
  std::vector<language> languages_;
  std::vector<resource_source> sources_;
  std::vector<entity_schema> entities_;
  std::vector<std::string> terms_;
  language_id fallback_{};
};

} // namespace devils_engine::lyricist
