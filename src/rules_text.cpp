#include "rules_text.hpp"

#include <algorithm>
#include <array>

#include "regex.hpp"
#include "unicode.hpp"

namespace rules {

namespace {

const std::string basic_plane = "(?![\\x{10000}-\\x{10FFFF}])";

std::size_t character_size(std::string_view text) {
  const auto lead = static_cast<unsigned char>(text.front());
  const std::size_t size = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
  return std::min(size, text.size());
}

bool has_letter_not_lowercase(std::string_view text) {
  static const Regex letter_not_lowercase(basic_plane + "(?=\\p{L})\\P{Lowercase}");
  return letter_not_lowercase.find(text);
}

char ascii_lowercase(char character) { return character >= 'A' && character <= 'Z' ? static_cast<char>(character + 32) : character; }

bool is_latin1_capital(std::string_view character) {
  if (character.size() != 2 || character[0] != '\xC3') return false;
  const auto trail = static_cast<unsigned char>(character[1]);
  return trail >= 0x80 && trail <= 0x9E && trail != 0x97;
}

}  // namespace

std::string_view trim(std::string_view text) {
  while (!text.empty() && static_cast<unsigned char>(text.front()) <= ' ') text.remove_prefix(1);
  while (!text.empty() && static_cast<unsigned char>(text.back()) <= ' ') text.remove_suffix(1);
  return text;
}

std::string replace_all(std::string_view text, std::string_view wrong, std::string_view right) {
  std::string result;
  for (std::size_t from = 0;;) {
    const auto found = text.find(wrong, from);
    result.append(text.substr(from, found - from));
    if (found == std::string_view::npos) return result;
    result.append(right);
    from = found + wrong.size();
  }
}

std::string_view without_comment(std::string_view line) { return trim(line.substr(0, line.find('#'))); }

bool is_whitespace(std::string_view token) {
  static constexpr std::array<std::string_view, 19> unicode_spaces{"\u00A0", "\u1680", "\u2000", "\u2001", "\u2002", "\u2003", "\u2004",
                                                                   "\u2005", "\u2006", "\u2008", "\u2009", "\u200A", "\u200B", "\u2028",
                                                                   "\u2029", "\u202F", "\u205F", "\u3000", "\uFEFF"};
  if (token == "\x01" || token == "\x02") return false;
  return std::ranges::all_of(token, [](unsigned char byte) { return byte <= ' '; }) || std::ranges::contains(unicode_spaces, token);
}

std::vector<std::string> split(std::string_view text, char separator) {
  std::vector<std::string> parts;
  for (std::size_t start = 0; start <= text.size();) {
    const auto end = std::min(text.find(separator, start), text.size());
    parts.emplace_back(text.substr(start, end - start));
    start = end + 1;
  }
  while (parts.size() > 1 && parts.back().empty()) parts.pop_back();
  return parts;
}

bool is_single_character(std::string_view text) { return !text.empty() && text.size() < 4 && character_size(text) == text.size(); }

bool is_letter(std::string_view character) {
  static const Regex letter("\\p{L}");
  return letter.matches(character);
}

bool contains_digit(std::string_view text) {
  static const Regex digit(basic_plane + "\\p{Nd}");
  return digit.find(text);
}

bool is_all_uppercase(std::string_view text) {
  static const Regex lowercase_letter(basic_plane + "(?=\\p{L})\\p{Lowercase}");
  return !lowercase_letter.find(text);
}

bool is_capitalized(std::string_view text) {
  return starts_with_uppercase(text) && !has_letter_not_lowercase(text.substr(character_size(text)));
}

bool is_mixed_case(std::string_view text) { return !is_all_uppercase(text) && !is_capitalized(text) && has_letter_not_lowercase(text); }

bool is_camel_case(std::string_view text) {
  static const Regex camel_case("[a-z]+[A-Z][A-Za-z]+");
  return camel_case.matches(text);
}

bool starts_with_uppercase(std::string_view text) {
  static const Regex uppercase_start("^" + basic_plane + "\\p{Uppercase}");
  return uppercase_start.find(text);
}

bool starts_with_lowercase(std::string_view text) {
  static const Regex lowercase_start("^" + basic_plane + "\\p{Lowercase}");
  return lowercase_start.find(text);
}

std::string uncapitalize(std::string_view text) {
  if (text.empty()) return {};
  const auto size = character_size(text);
  return lowercase(text.substr(0, size)).append(text.substr(size));
}

Symbol lowercased(Symbol text) {
  static SymbolMemo<Symbol> memo;
  return memo.get(text, [](std::string_view word) { return intern(lowercase(word)); });
}

std::string replace_first_ignoring_case(std::string_view text, std::string_view needle, std::string_view replacement) {
  const auto found = std::ranges::search(text, needle, {}, ascii_lowercase, ascii_lowercase);
  std::string out(text.begin(), found.begin());
  if (found.empty()) return out;
  out += replacement;
  out.append(found.begin() + needle.size(), text.end());
  return out;
}

std::string specific_id(std::string_view rule, std::string_view text) {
  const std::string name = uppercase(text);
  std::string id(rule);
  id += '_';
  for (std::string_view rest = trim(name); !rest.empty(); rest.remove_prefix(character_size(rest))) {
    const auto character = rest.substr(0, character_size(rest));
    if ((character[0] >= 'A' && character[0] <= 'Z') || is_latin1_capital(character)) {
      id += character;
    } else if (character == "'") {
      id += "_Q_";
    } else {
      id += character.size() == 4 ? "__" : "_";
    }
  }
  return id;
}

bool has_tag(const Token& token, Symbol tag) { return std::ranges::contains(token.readings, tag, &Reading::tag); }

bool has_tag_containing(const Token& token, std::string_view part) {
  return std::ranges::any_of(token.readings, [&](const Reading& reading) { return view(reading.tag).contains(part); });
}

bool preceded_by_whitespace(const Token& token) { return !view(token.whitespace_before).empty(); }

}  // namespace rules
