#include "unicode.hpp"

#include <locale.h>
#include <wctype.h>

#include <stdexcept>

namespace {

locale_t unicode_locale() {
  static const locale_t instance = [] {
    const locale_t created = newlocale(LC_CTYPE_MASK, "C.UTF-8", nullptr);
    if (!created) throw std::runtime_error("the C.UTF-8 locale is missing");
    return created;
  }();
  return instance;
}

char32_t next_code_point(std::string_view text, std::size_t& position) {
  const auto lead = static_cast<unsigned char>(text[position++]);
  if (lead < 0x80) return lead;
  const int trailing = lead >= 0xF0 ? 3 : lead >= 0xE0 ? 2 : 1;
  char32_t code_point = lead & (0x3F >> trailing);
  for (int i = 0; i < trailing && position < text.size(); ++i)
    code_point = code_point << 6 | (static_cast<unsigned char>(text[position++]) & 0x3F);
  return code_point;
}

}  // namespace

void append_utf8(std::string& out, char32_t code_point) {
  if (code_point < 0x80) {
    out += static_cast<char>(code_point);
    return;
  }
  const int trailing = code_point >= 0x10000 ? 3 : code_point >= 0x800 ? 2 : 1;
  out += static_cast<char>((0xFF00 >> (trailing + 1) & 0xFF) | code_point >> 6 * trailing);
  for (int i = trailing - 1; i >= 0; --i) out += static_cast<char>(0x80 | (code_point >> 6 * i & 0x3F));
}

std::string uppercase(std::string_view text) {
  std::string out;
  for (std::size_t position = 0; position < text.size();) {
    const char32_t code_point = next_code_point(text, position);
    if (code_point == U'ß') {
      out += "SS";
    } else {
      append_utf8(out, towupper_l(code_point, unicode_locale()));
    }
  }
  return out;
}

std::string lowercase(std::string_view text) {
  std::string out;
  for (std::size_t position = 0; position < text.size();) {
    const char32_t code_point = next_code_point(text, position);
    if (code_point == U'İ') {
      out += "i\u0307";
    } else {
      append_utf8(out, towlower_l(code_point, unicode_locale()));
    }
  }
  return out;
}

std::string uppercase_first(std::string_view text) {
  if (text == "ß") return "SS";
  for (std::size_t position = 0; position < text.size();) {
    const std::size_t start = position;
    const char32_t code_point = next_code_point(text, position);
    if (!iswalnum_l(code_point, unicode_locale())) continue;
    std::string out(text.substr(0, start));
    append_utf8(out, towupper_l(code_point, unicode_locale()));
    out += text.substr(position);
    return out;
  }
  return std::string(text);
}

std::size_t utf16_length(std::string_view text) {
  std::size_t units = 0;
  for (std::size_t position = 0; position < text.size();) units += next_code_point(text, position) >= 0x10000 ? 2 : 1;
  return units;
}
