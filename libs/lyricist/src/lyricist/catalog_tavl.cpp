#include <devils_engine/lyricist/catalog.h>
#include <devils_engine/utils/error.h>

#include <set>
#include <utility>
#include <tavl/parser.h>

namespace devils_engine::lyricist {
namespace {

class catalog_reader {
public:
  catalog_reader(resource_source source, const std::string_view text) : output_{std::move(source), {}, {}} {
    parser_.add_default_operator();
    parser_.flush(text);
    parser_.finish();
  }

  catalog_layer read() {
    using event = tavl::event_type;
    for (;;) {
      const auto name = next();
      if (name.type == event::eof) return std::move(output_);
      const auto language = field(name, languages_);
      const auto object = next();
      if (object.type != event::object_begin) invalid(object, "object of translated keys");
      output_.languages.push_back(language);
      read_object(language, "", 0);
      end_field();
    }
  }

private:
  [[noreturn]] void invalid(const tavl::event& item, const std::string_view expected) const {
    const auto& span = item.token.span;
    utils::error{}("lyricist module '{}' file '{}' at {}:{}: expected {}, got {}",
                   output_.source.module, output_.source.file, span.line + 1, span.column + 1,
                   expected, tavl::to_string(item.type));
  }

  tavl::event next() {
    using event = tavl::event_type;
    for (;;) {
      const auto [item, error] = parser_.poll_event();
      if (error.type != tavl::error_type::no_error) {
        utils::error{}("lyricist module '{}' file '{}' at {}:{}: TAVL {}",
                       output_.source.module, output_.source.file, error.span.line + 1,
                       error.span.column + 1, tavl::to_string(error.type));
      }
      if (item.type != event::row_begin && item.type != event::empty_row && item.type != event::got_comment) {
        return item;
      }
    }
  }

  std::string field(const tavl::event& name, std::set<std::string>& seen) {
    if (name.type != tavl::event_type::got_row_identifier) invalid(name, "named field");
    auto key = parser_.to_string(name.token);
    if (key.empty() || key.find('.') != std::string::npos || !seen.insert(key).second) {
      utils::error{}("lyricist module '{}' file '{}' at {}:{}: invalid or repeated field '{}'",
                     output_.source.module, output_.source.file, name.token.span.line + 1,
                     name.token.span.column + 1, key);
    }
    const auto op = next();
    if (op.type != tavl::event_type::got_row_operator || parser_.content(op.token.span) != "=") {
      invalid(op, "'=' after field name");
    }
    return key;
  }

  void end_field() {
    const auto end = next();
    if (end.type != tavl::event_type::row_end) invalid(end, "end of field");
  }

  void read_object(const std::string& language, const std::string& prefix, const size_t depth) {
    using event = tavl::event_type;
    using token = tavl::token_type;
    std::set<std::string> fields;
    for (;;) {
      const auto name = next();
      if (name.type == event::object_end) return;
      auto key = prefix + field(name, fields);
      const auto item = next();
      if (item.type == event::object_begin) {
        if (depth == 63) invalid(item, "string leaf within 64 key segments");
        read_object(language, key + ".", depth + 1);
      } else {
        if (item.type != event::got_token ||
            (item.token.type != token::doublequote_string && item.token.type != token::singlequote_string)) {
          invalid(item, "quoted translation or nested object");
        }
        output_.translations.push_back({language, std::move(key), parser_.to_string(item.token)});
      }
      end_field();
    }
  }

  catalog_layer output_;
  tavl::parser parser_;
  std::set<std::string> languages_;
};

} // namespace

catalog_layer read_catalog_tavl(resource_source source, const std::string_view text) {
  return catalog_reader(std::move(source), text).read();
}

} // namespace devils_engine::lyricist
