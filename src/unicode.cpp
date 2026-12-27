#include "unicode.hpp"

#include <locale.h>
#include <wctype.h>

#include <algorithm>
#include <stdexcept>

namespace {

constexpr std::string_view replacement_character = "\uFFFD";

bool is_continuation(char byte) { return (static_cast<unsigned char>(byte) & 0xC0) == 0x80; }

locale_t unicode_locale() {
  static const locale_t instance = [] {
    const locale_t created = newlocale(LC_CTYPE_MASK, "C.UTF-8", nullptr);
    if (!created) throw std::runtime_error("the C.UTF-8 locale is missing");
    return created;
  }();
  return instance;
}

std::size_t valid_sequence_length(std::string_view text) {
  const auto byte = [&](std::size_t i) { return static_cast<unsigned char>(text[i]); };
  const auto continues = [&](std::size_t i) { return i < text.size() && is_continuation(text[i]); };
  const auto lead = byte(0);
  if (lead < 0x80) return 1;
  if (lead >= 0xC2 && lead <= 0xDF) return continues(1) ? 2 : 0;
  if (lead >= 0xE0 && lead <= 0xEF) {
    if (!continues(1) || !continues(2)) return 0;
    const bool overlong = lead == 0xE0 && byte(1) < 0xA0;
    const bool surrogate = lead == 0xED && byte(1) >= 0xA0;
    return overlong || surrogate ? 0 : 3;
  }
  if (lead >= 0xF0 && lead <= 0xF4) {
    if (!continues(1) || !continues(2) || !continues(3)) return 0;
    const bool overlong = lead == 0xF0 && byte(1) < 0x90;
    const bool beyond_unicode = lead == 0xF4 && byte(1) >= 0x90;
    return overlong || beyond_unicode ? 0 : 4;
  }
  return 0;
}

}  // namespace

int continuation_bytes(char lead) {
  const auto byte = static_cast<unsigned char>(lead);
  return byte >= 0xF0 ? 3 : byte >= 0xE0 ? 2 : byte >= 0xC0 ? 1 : 0;
}

char32_t next_code_point(std::string_view text, std::size_t& position) {
  const char lead = text[position++];
  const int trailing = continuation_bytes(lead);
  char32_t code_point = static_cast<unsigned char>(lead);
  if (trailing > 0) code_point &= 0x3F >> trailing;
  for (int i = 0; i < trailing && position < text.size(); ++i)
    code_point = code_point << 6 | (static_cast<unsigned char>(text[position++]) & 0x3F);
  return code_point;
}

std::size_t next_character(std::string_view text, std::size_t position) {
  if (position >= text.size()) return text.size();
  do ++position;
  while (position < text.size() && is_continuation(text[position]));
  return position;
}

std::size_t previous_character(std::string_view text, std::size_t position) {
  if (position == 0) return 0;
  do --position;
  while (position > 0 && is_continuation(text[position]));
  return position;
}

void append_utf8(std::string& out, char32_t code_point) {
  if (code_point < 0x80) {
    out += static_cast<char>(code_point);
    return;
  }
  const int trailing = code_point >= 0x10000 ? 3 : code_point >= 0x800 ? 2 : 1;
  out += static_cast<char>((0xFF00 >> (trailing + 1) & 0xFF) | code_point >> 6 * trailing);
  for (int i = trailing - 1; i >= 0; --i) out += static_cast<char>(0x80 | (code_point >> 6 * i & 0x3F));
}

std::string replace_invalid_utf8(std::string_view text) {
  std::string valid;
  valid.reserve(text.size());
  while (!text.empty()) {
    const auto size = valid_sequence_length(text);
    valid.append(size ? text.substr(0, size) : replacement_character);
    text.remove_prefix(std::max<std::size_t>(size, 1));
  }
  return valid;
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
