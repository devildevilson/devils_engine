#include "inline_message.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include <devils_engine/visage/font.h>
#include <devils_engine/visage/header.h>
#include <devils_engine/visage/user_interface.h>

namespace devils_engine::lc01 {
namespace {

enum class artwork { none,
                     portrait,
                     shield,
                     envoy,
                     marshal };

struct inline_icon {
  artwork art = artwork::none;
  float width = 0;
  float height = 0;

  float advance() const {
    return art == artwork::none ? 0.0f : width + 5.0f;
  }
};

inline_icon icon_for(const std::string_view name, const float available) {
  inline_icon icon;
  if (name == "portrait") icon = {artwork::portrait, 16, 16};
  if (name == "shield") icon = {artwork::shield, 16, 16};
  if (name == "envoy") icon = {artwork::envoy, 38, 48};
  if (name == "marshal") icon = {artwork::marshal, 54, 66};
  // Keep a little space for the start of the label even in a very narrow panel.
  if (icon.width > available * 0.55f) {
    const float scale = available * 0.55f / icon.width;
    icon.width *= scale;
    icon.height *= scale;
  }
  return icon;
}

struct part {
  sol::table fields;
  std::string text;
  std::string term;
  inline_icon icon;
  std::string tone;
  sol::optional<sol::table> link;
  bool bold;
  bool italic;
};

std::vector<part> read_parts(const sol::table& fragments, const float width) {
  const auto count = fragments.size();
  std::vector<part> parts;
  parts.reserve(count);
  for (size_t i = 1; i <= count; ++i) {
    const auto item = fragments.raw_get<sol::table>(i);
    parts.push_back({item, item.get<std::string>("text"), item.get_or("term", std::string{}),
                     icon_for(item.get_or("icon", std::string{}), width), item.get_or("tone", std::string{}),
                     item.get<sol::optional<sol::table>>("link"), item.get_or("bold", false), item.get_or("italic", false)});
  }
  return parts;
}

struct run {
  size_t index;
  std::string_view text;
  inline_icon icon;
  float width;
  float x = 0;
  float y = 0;
  float line_height = 0;
};

struct layout {
  std::vector<run> runs;
  float height = 0;
};

class line_breaker {
public:
  line_breaker(const nk_user_font& roman, const nk_user_font& italic, const float width)
    : roman_(roman), italic_(italic), width_(width), content_height_(std::ceil(roman.height)) {}

  layout fit(const std::vector<part>& parts) {
    for (size_t index = 0; index < parts.size(); ++index) {
      const auto& part = parts[index];
      auto remaining = std::string_view(part.text);
      auto icon = part.icon;
      const auto& font = part.italic ? italic_ : roman_;

      // An entity that fits on one line travels with its icon and opening quote.
      if ((part.link || icon.advance() != 0) && remaining.find_first_of("\r\n") == remaining.npos &&
          measure(font, remaining) + icon.advance() <= width_) {
        add(index, remaining, icon, font);
        continue;
      }

      while (!remaining.empty()) {
        const auto delimiter = remaining.find_first_of(" \t\r\n");
        const auto word = remaining.substr(0, delimiter);
        if (!word.empty()) {
          add(index, word, std::exchange(icon, {}), font);
        }
        if (delimiter == remaining.npos) break;
        finish_word(parts);
        const auto whitespace = remaining[delimiter];
        if (whitespace == '\r' || whitespace == '\n') {
          finish_line();
          const bool crlf = whitespace == '\r' && remaining.substr(delimiter, 2) == "\r\n";
          remaining.remove_prefix(delimiter + (crlf ? 2 : 1));
        } else {
          gap_ += measure(font, whitespace == '\t' ? "    " : " ");
          remaining.remove_prefix(delimiter + 1);
        }
      }
      if (icon.advance() != 0) add(index, {}, icon, font);
    }
    finish_word(parts);
    finish_line();
    return std::move(result_);
  }

private:
  float measure(const nk_user_font& font, const std::string_view text) const {
    // Styled faces use the same point size and their own advances.
    return text.empty() ? 0.0f : font.width(font.userdata, roman_.height, text.data(), int(text.size()));
  }

  void add(const size_t index, const std::string_view text, const inline_icon icon, const nk_user_font& font) {
    const float width = measure(font, text) + icon.advance();
    pending_.push_back({index, text, icon, width});
    word_width_ += width;
  }

  void place(run item) {
    item.x = x_;
    x_ += item.width;
    content_height_ = std::max(content_height_, item.icon.height);
    result_.runs.push_back(item);
  }

  void finish_line() {
    const float height = std::ceil(content_height_) + 7.0f;
    for (size_t i = line_start_; i < result_.runs.size(); ++i) {
      auto& item = result_.runs[i];
      item.y = result_.height;
      item.line_height = height;
    }
    line_start_ = result_.runs.size();
    result_.height += height;
    content_height_ = std::ceil(roman_.height);
    x_ = 0;
    gap_ = 0;
  }

  void finish_word(const std::vector<part>& parts) {
    if (pending_.empty()) return;
    if (x_ > 0 && x_ + gap_ + word_width_ > width_) finish_line();
    if (x_ > 0) x_ += gap_;

    if (word_width_ <= width_) {
      for (const auto& item : pending_) {
        place(item);
      }
    } else {
      for (auto item : pending_) {
        place_long_run(item, parts[item.index].italic ? italic_ : roman_);
      }
    }
    pending_.clear();
    word_width_ = 0;
    gap_ = 0;
  }

  void place_long_run(run item, const nk_user_font& font) {
    if (x_ + item.width <= width_) {
      place(item);
      return;
    }

    // A word wider than an empty line breaks at UTF-8 codepoint boundaries.
    while (!item.text.empty()) {
      size_t length = 0;
      float advance = item.icon.advance();
      while (length < item.text.size()) {
        nk_rune codepoint;
        const auto count = nk_utf_decode(item.text.data() + length, &codepoint, int(item.text.size() - length));
        const auto next = length + size_t(std::max(count, 1));
        const float next_width = item.icon.advance() + measure(font, item.text.substr(0, next));
        if (x_ + next_width > width_ && (length != 0 || x_ > 0)) break;
        length = next;
        advance = next_width;
      }
      if (length == 0) {
        finish_line();
        continue;
      }
      place({item.index, item.text.substr(0, length), item.icon, advance});
      item.text.remove_prefix(length);
      item.icon = {};
      if (!item.text.empty()) finish_line();
    }
  }

  const nk_user_font& roman_;
  const nk_user_font& italic_;
  float width_;
  layout result_;
  std::vector<run> pending_;
  size_t line_start_ = 0;
  float word_width_ = 0;
  float x_ = 0;
  float gap_ = 0;
  float content_height_;
};

void draw_icon(nk_command_buffer& out, const inline_icon icon, const float x, const float y, const nk_color color) {
  const auto rect = [&](const float left, const float top, const float width, const float height) {
    return nk_rect(x + left * icon.width, y + top * icon.height, width * icon.width, height * icon.height);
  };
  if (icon.art == artwork::portrait) {
    nk_fill_circle(&out, rect(0.31f, 0.06f, 0.38f, 0.38f), color);
    nk_fill_rect(&out, rect(0.125f, 0.5f, 0.75f, 0.44f), 3, color);
  } else if (icon.art == artwork::shield) {
    const float outline[]{x + icon.width * 0.06f, y + icon.height * 0.125f, x + icon.width * 0.94f, y + icon.height * 0.125f,
                          x + icon.width * 0.88f, y + icon.height * 0.625f, x + icon.width * 0.5f, y + icon.height * 0.94f,
                          x + icon.width * 0.125f, y + icon.height * 0.625f};
    nk_fill_polygon(&out, outline, 5, color);
    nk_stroke_line(&out, x + icon.width * 0.5f, y + icon.height * 0.25f,
                   x + icon.width * 0.5f, y + icon.height * 0.69f, 1, nk_rgb(42, 45, 51));
  } else if (icon.art == artwork::envoy || icon.art == artwork::marshal) {
    const bool envoy = icon.art == artwork::envoy;
    const auto coat = envoy ? nk_rgb(67, 92, 146) : nk_rgb(117, 55, 66);
    const auto hair = envoy ? nk_rgb(64, 39, 36) : nk_rgb(106, 78, 55);
    nk_fill_rect(&out, rect(0, 0, 1, 1), 4, color);
    nk_fill_rect(&out, rect(0.045f, 0.035f, 0.91f, 0.93f), 3, nk_rgb(28, 36, 52));
    nk_fill_circle(&out, rect(0.15f, 0.12f, 0.7f, 0.61f), hair);
    nk_fill_rect(&out, rect(0.13f, 0.57f, 0.74f, 0.36f), 5, coat);
    nk_fill_circle(&out, rect(0.29f, 0.235f, 0.42f, 0.35f), nk_rgb(170, 121, 88));
    nk_fill_rect(&out, rect(0.28f, 0.18f, 0.44f, 0.13f), 2, hair);
    nk_fill_circle(&out, rect(0.44f, 0.71f, 0.12f, 0.1f), nk_rgb(206, 163, 84));
  }
}

nk_color foreground(const part& part, const bool hover, const nk_color normal) {
  if (part.link) return hover ? nk_rgb(178, 225, 255) : nk_rgb(118, 195, 242);
  if (!part.term.empty()) return hover ? nk_rgb(255, 228, 159) : nk_rgb(232, 182, 103);
  if (part.tone == "favorable") return nk_rgb(134, 220, 156);
  if (part.tone == "unfavorable") return nk_rgb(250, 148, 148);
  return normal;
}

struct nk_rect bounds_of(const struct nk_rect widget, const run& item) {
  return nk_rect(widget.x + item.x, widget.y + item.y, item.width, item.line_height);
}

void paint(visage::user_interface& ui, const visage::font_t& italic, const std::vector<part>& parts, const layout& text,
           const struct nk_rect widget, const std::optional<size_t> hovered, const nk_color normal) {
  auto& context = *ui.ctx_native();
  auto& canvas = *nk_window_get_canvas(&context);
  const float font_height = context.style.font->height;
  bool using_bold = false;
  bool using_italic = false;

  for (const auto& item : text.runs) {
    const auto bounds = bounds_of(widget, item);
    if (bounds.y + bounds.h <= canvas.clip.y || bounds.y >= canvas.clip.y + canvas.clip.h) continue;
    const auto& part = parts[item.index];
    if (using_bold != part.bold || using_italic != part.italic) {
      if (using_bold || using_italic) ui.pop_font();
      using_bold = part.bold;
      using_italic = part.italic;
      if (using_bold || using_italic) {
        ui.push_font(using_italic ? &italic : nullptr, font_height, {.boldness = using_bold ? 0.12f : 0.0f});
      }
    }

    const auto color = foreground(part, hovered == item.index, normal);
    const float top = bounds.y + (bounds.h - font_height) * 0.5f;
    const float icon_space = item.icon.advance();
    if (icon_space != 0) draw_icon(canvas, item.icon, bounds.x, bounds.y + (bounds.h - item.icon.height) * 0.5f, color);
    nk_draw_text(&canvas, nk_rect(bounds.x + icon_space, top, std::ceil(item.width - icon_space), font_height),
                 item.text.data(), int(item.text.size()), context.style.font, nk_rgba(0, 0, 0, 0), color);
  }
  if (using_bold || using_italic) ui.pop_font();
}

} // namespace

inline_message::inline_message(visage::user_interface& ui, const visage::font_t& italic)
  : ui_(ui), context_(*ui.ctx_native()), italic_(italic) {}

sol::object inline_message::draw(const sol::table& fragments, const sol::table& terms, const sol::this_state state) {
  const auto nil = sol::make_object(state, sol::nil);
  if (context_.current == nullptr || context_.style.font == nullptr) return nil;

  const float width = std::max(1.0f, context_.current->layout->bounds.w - 2 * outline_gutter);
  const auto parts = read_parts(fragments, width);
  const auto text = line_breaker(*context_.style.font, *italic_.nkfont, width).fit(parts);

  nk_layout_row_dynamic(&context_, text.height, 1);
  struct nk_rect widget;
  const auto widget_state = nk_widget(&widget, &context_);
  if (widget_state == NK_WIDGET_INVALID) return nil;
  widget.x += outline_gutter;
  const auto& canvas = *nk_window_get_canvas(&context_);

  std::optional<size_t> hovered;
  bool clicked = false;
  const auto& input = context_.input;
  if (widget_state == NK_WIDGET_VALID && nk_input_is_mouse_hovering_rect(&input, canvas.clip)) {
    for (const auto& item : text.runs) {
      const auto& part = parts[item.index];
      const auto bounds = bounds_of(widget, item);
      if ((part.link || !part.term.empty()) && nk_input_is_mouse_hovering_rect(&input, bounds)) {
        hovered = item.index;
        clicked = part.link && nk_input_is_mouse_click_down_in_rect(&input, NK_BUTTON_LEFT, bounds, nk_true);
        break;
      }
    }
  }

  paint(ui_, italic_, parts, text, widget, hovered, context_.style.text.color);
  if (!hovered) return nil;
  const auto& part = parts[*hovered];
  if (clicked) return part.fields;
  tooltip_ = part.link ? part.text : terms.get_or(part.term, std::string{});
  return nil;
}

bool inline_message::button(const sol::table& fragments) {
  if (context_.current == nullptr || context_.style.font == nullptr) return false;

  constexpr float inset = 8.0f;
  const float button_width = std::max(1.0f, context_.current->layout->bounds.w - 2 * outline_gutter);
  const float text_width = std::max(1.0f, button_width - 2 * inset);
  const auto parts = read_parts(fragments, text_width);
  const auto text = line_breaker(*context_.style.font, *italic_.nkfont, text_width).fit(parts);

  const float height = text.height + 2 * inset;
  nk_layout_space_begin(&context_, NK_STATIC, height, 1);
  nk_layout_space_push(&context_, nk_rect(outline_gutter, 0, button_width, height));
  auto bounds = nk_widget_bounds(&context_);
  const bool pressed = nk_button_text(&context_, "", 0);
  nk_layout_space_end(&context_);
  bounds.x += inset;
  bounds.y += inset;

  const auto& style = context_.style.button;
  const auto state = context_.last_widget_state;
  const auto color = (state & NK_WIDGET_STATE_ACTIVED) ? style.text_active
                     : (state & NK_WIDGET_STATE_HOVER) ? style.text_hover
                                                       : style.text_normal;
  paint(ui_, italic_, parts, text, bounds, std::nullopt, color);
  return pressed;
}

// Nuklear tooltip popups are appended after the main window's widgets.
void inline_message::show_tooltip() {
  if (tooltip_.empty()) return;
  nk_tooltip(&context_, tooltip_.c_str());
  tooltip_.clear();
}

} // namespace devils_engine::lc01
