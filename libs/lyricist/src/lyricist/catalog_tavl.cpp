#include <devils_engine/lyricist/catalog.h>
#include <devils_engine/utils/error.h>

#include <set>
#include <utility>
#include <tavl/parser.h>

namespace devils_engine::lyricist {
namespace {

class catalog_reader {
public:
  catalog_reader(resource_source source, const std::string_view language, const std::string_view text)
    : output_{std::move(source), {}, {std::string(language)}} {
    parser_.add_default_operator();
    parser_.flush(text);
    parser_.finish();
  }

  catalog_layer read() {
    read_fields("", 0, tavl::event_type::eof);
    return std::move(output_);
  }

private:
  [[noreturn]] void invalid(const tavl::event& item, const std::string_view expected) const {
    const auto& span = item.token.span;
    utils::error{}("lyricist language '{}' module '{}' file '{}' at {}:{}: expected {}, got {}",
                   output_.languages.front(), output_.source.module, output_.source.file, span.line + 1, span.column + 1,
                   expected, tavl::to_string(item.type));
  }

  tavl::event next() {
    using event = tavl::event_type;
    for (;;) {
      const auto [item, error] = parser_.poll_event();
      if (error.type != tavl::error_type::no_error) {
        utils::error{}("lyricist language '{}' module '{}' file '{}' at {}:{}: TAVL {}",
                       output_.languages.front(), output_.source.module, output_.source.file, error.span.line + 1,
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
      utils::error{}("lyricist language '{}' module '{}' file '{}' at {}:{}: invalid or repeated field '{}'",
                     output_.languages.front(), output_.source.module, output_.source.file, name.token.span.line + 1,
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

  void read_fields(const std::string& prefix, const size_t depth, const tavl::event_type end) {
    using event = tavl::event_type;
    using token = tavl::token_type;
    std::set<std::string> fields;
    for (;;) {
      const auto name = next();
      if (name.type == end) {
        if (fields.empty()) {
          if (prefix.empty()) invalid(name, "at least one translated key");
          const auto& span = name.token.span;
          utils::error{}("lyricist language '{}' key '{}' module '{}' file '{}' at {}:{}: empty block",
                         output_.languages.front(), prefix, output_.source.module, output_.source.file,
                         span.line + 1, span.column + 1);
        }
        return;
      }
      auto key = field(name, fields);
      if (!prefix.empty()) key.insert(0, prefix + ".");
      const auto item = next();
      if (item.type == event::object_begin) {
        if (depth == 63) invalid(item, "string leaf within 64 key segments");
        read_fields(key, depth + 1, event::object_end);
      } else {
        if (item.type != event::got_token ||
            (item.token.type != token::doublequote_string && item.token.type != token::singlequote_string)) {
          invalid(item, "quoted translation or nested object");
        }
        output_.translations.push_back({output_.languages.front(), std::move(key), parser_.to_string(item.token)});
      }
      end_field();
    }
  }

  catalog_layer output_;
  tavl::parser parser_;
};

} // namespace

catalog_layer read_catalog_tavl(resource_source source, const std::string_view language, const std::string_view text) {
  return catalog_reader(std::move(source), language, text).read();
}

} // namespace devils_engine::lyricist
