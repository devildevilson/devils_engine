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

// One file contains message keys for the supplied language.
catalog_layer read_catalog_tavl(resource_source source, std::string_view language, std::string_view text);

enum class good_sign { neither,
                       positive,
                       negative };
enum class tone { neutral,
                  favorable,
                  unfavorable };

struct argument_schema {
  std::string name;
  std::string type; // "text", "integer", "real", "choice" or a registered entity type
  good_sign benefit = good_sign::neither;
  bool required_in_translation = true;
  std::vector<std::string> choices{}; // symbolic domain for "choice"
};

enum class selection_kind { plural,
                            named };

struct selection_schema {
  selection_kind kind;
  std::string argument;
};

struct message_schema {
  std::string key;
  std::vector<argument_schema> arguments;
  std::optional<selection_schema> selection{};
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

using value = std::variant<std::string, int64_t, entity_ref, double>;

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
  std::string error{}; // populated for a runtime placeholder

  static message placeholder(std::string_view key, std::string error, std::string_view language = {});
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
  size_t message_count() const noexcept {
    return entries_.size();
  }
  std::string_view key(message_id id) const;
  std::span<const argument_schema> arguments(message_id id) const;
  std::vector<std::string_view> fallback_keys(language_id language) const;
  // With no arguments this reports the ordinary template or the "other" branch.
  const resource_source& source(language_id language, message_id id) const;
  const resource_source& source(language_id language, message_id id, std::span<const value> values) const;

  // Arguments are in schema order. IDs belong to this catalog generation.
  // Invalid runtime inputs return a renderable placeholder with a diagnostic.
  message format(language_id language, message_id id, std::span<const value> values = {},
                 const entity_reader& read_entity = {}) const;

private:
  catalog() = default;

  enum class operation { literal,
                         term,
                         argument };

  enum class number_format { shortest,
                             fixed,
                             percent };

  struct instruction {
    operation op = operation::literal;
    size_t offset = 0;
    size_t length = 0;
    size_t index = 0;
    size_t property = 0;
    size_t form = 0;
    bool quoted = false;
    text_style style{};
    number_format number = number_format::shortest;
    int decimals = 0;
  };

  struct compiled_template {
    std::string text;
    std::vector<instruction> code;
    size_t source = 0;
  };

  struct program {
    std::optional<compiled_template> other;
    std::vector<std::optional<compiled_template>> variants;
  };

  struct entry {
    std::string key;
    std::vector<argument_schema> arguments;
    std::vector<size_t> entity_types;
    std::optional<size_t> selector{};
    selection_kind selection = selection_kind::named;
  };

  struct language {
    std::string code;
    std::vector<program> slots;
  };

  static compiled_template compile_template(const translation& input, const resource_source& source, size_t source_index,
                                            const entry& definition, const catalog_schema& schema);
  const entry& definition(message_id id) const;
  const language& get_language(language_id id) const;
  const language& template_language(language_id language, message_id id) const;
  static std::string argument_error(const entry& definition, std::span<const value> values);
  static const compiled_template& select(const language& language, message_id id, const entry& definition,
                                         std::span<const value> values);

  std::map<std::string, message_id, std::less<>> keys_;
  std::vector<entry> entries_;
  std::vector<language> languages_;
  std::vector<resource_source> sources_;
  std::vector<entity_schema> entities_;
  std::vector<std::string> terms_;
  language_id fallback_{};
};

} // namespace devils_engine::lyricist
