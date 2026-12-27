#include "rules_casing.hpp"

#include <array>

#include "regex.hpp"
#include "unicode.hpp"

namespace rules {

namespace {

const std::string line_character = "[^\\n\\r\\x{85}\\x{2028}\\x{2029}]";

bool is_opening_mark(std::string_view text) {
  static constexpr std::array<std::string_view, 9> marks{"\"", "'", "„", "»", "«", "“", "‘", "¡", "¿"};
  return std::ranges::contains(marks, text);
}

bool is_line_end_or_quote(std::string_view text) {
  static constexpr std::array<std::string_view, 11> marks{" ", "\"", "'", "„", "«", "»", "‘", "’", "“", "”", "\n"};
  return std::ranges::contains(marks, text);
}

bool ends_sentence(std::string_view text) { return text == "." || text == "?" || text == "!" || text == "…"; }

bool contains_ascii_digit(std::string_view text) {
  return std::ranges::any_of(text, [](char character) { return character >= '0' && character <= '9'; });
}

bool is_blank(std::string_view text) {
  static const Regex blank("[\\x{0}- \\x{A0}]*");
  return blank.matches(text);
}

bool is_list_number(std::string_view text) {
  static const Regex numeral("[a-z]|(m{0,4}(c[md]|d?c{0,3})(x[cl]|l?x{0,3})(i[xv]|v?i{0,3}))$");
  return numeral.matches(text);
}

bool is_url_or_email(std::string_view text) {
  static const Regex url("([a-zA-Z0-9][a-zA-Z0-9-]+\\.)?([a-zA-Z0-9][a-zA-Z0-9-]+)\\.([a-zA-Z0-9][a-zA-Z0-9-]+)/" + line_character + "*");
  static const Regex email(
      "(?<!:)@?\\b[a-zA-Z0-9.!#$%&'*+/=?^_`{|}~-]+@((\\[[0-9]{1,3}\\.[0-9]{1,3}\\.[0-9]{1,3}\\.[0-9]{1,3}\\])|"
      "(([a-zA-Z\\-0-9]+\\.)+[a-zA-Z]{2,}))\\b");
  static constexpr std::array<std::string_view, 4> prefixes{"http://", "https://", "ftp://", "www."};
  return std::ranges::any_of(prefixes, [&](std::string_view prefix) { return text.starts_with(prefix); }) || url.matches(text) ||
         email.matches(text);
}

bool is_numbered_list(std::string_view text) {
  static const Regex starts_with_number("\\d+\\. " + line_character + "*");
  static const Regex ends_with_number(line_character + "*\\n\\d+\\. ");
  return starts_with_number.matches(text) || ends_with_number.matches(text);
}

bool may_start_lowercase(std::string_view text) {
  static constexpr std::array<std::string_view, 8> exceptions{"n", "w", "x86", "ⓒ", "ø", "cc", "pH", "heylogin"};
  static const Regex single_lowercase_letter("^[a-z][A-Z]");
  return single_lowercase_letter.find(text) || std::ranges::contains(exceptions, text) || is_camel_case(text);
}

}  // namespace

void check_sentence_start(const Document& document, std::vector<Match>& matches) {
  static const Symbol url_tag = intern("_IS_URL");
  if (document.sentences.size() == 1 && document.sentences.front().tokens.size() == 2) return;

  std::string_view paragraph_end;
  const Sentence* previous = nullptr;
  for (const Sentence& sentence : document.sentences) {
    const auto count = word_count(sentence);
    if (count < 2) return;
    const std::size_t first = count >= 3 && is_opening_mark(view(word(sentence, 1).text)) ? 2 : 1;
    const Token& token = word(sentence, first);
    const auto text = view(token.text);
    auto last = view(word(sentence, count - 1).text);
    if (is_line_end_or_quote(last)) last = view(word(sentence, count - 2).text);

    const bool continues_list = paragraph_end == "," || paragraph_end == ";";
    const bool fragment = !paragraph_end.empty() && !ends_sentence(paragraph_end) && !ends_sentence(last);
    if (!is_blank(sentence.text)) paragraph_end = last;
    const Sentence* before = std::exchange(previous, &sentence);

    if (continues_list || fragment || !starts_with_lowercase(text) || contains_ascii_digit(text)) continue;
    const auto next = first + 1 < count ? view(word(sentence, first + 1).text) : std::string_view();
    if ((next == "." || next == ")") && is_list_number(text)) continue;
    if (word(sentence, 1).immunized || has_tag(token, url_tag) || is_url_or_email(text) || may_start_lowercase(text)) continue;
    if (before && is_numbered_list(before->text)) continue;
    const auto capitalized = uppercase_first(text);
    if (capitalized == text) continue;
    matches.push_back({"UPPERCASE_SENTENCE_START", sentence.offset + token.start, sentence.offset + token.end, {capitalized}, -11});
  }
}

SpecificCase::SpecificCase(const std::filesystem::path& data)
    : proper_spellings_([&] {
        std::map<std::string, std::string> spellings;
        for_each_entry(data / "resource/en/specific_case.txt", [&](std::string_view line) {
          const auto phrase = without_comment(line);
          if (!phrase.empty()) spellings.insert_or_assign(lowercase(phrase), phrase);
        });
        return spellings;
      }()) {}

void SpecificCase::check(const Sentence& sentence, std::vector<Match>& matches) const {
  for (std::size_t first = 1; first < word_count(sentence); ++first) {
    auto walk = proper_spellings_.start(lowercased(word(sentence, first).text));
    for (std::size_t last = first; !walk.finished();) {
      if (const auto* entry = walk.phrase()) {
        const std::string& proper = entry->second;
        std::string phrase(view(word(sentence, first).text));
        for (auto i = first + 1; i <= last; ++i) phrase.append(" ").append(view(word(sentence, i).text));
        const bool lowercase_at_start = first == 1 && !starts_with_uppercase(proper);
        if (!is_all_uppercase(phrase) && phrase != proper && !lowercase_at_start) {
          matches.push_back(
              {"EN_SPECIFIC_CASE", sentence.offset + word(sentence, first).start, sentence.offset + word(sentence, last).end, {proper}, 0});
        }
      }
      if (++last == word_count(sentence)) break;
      walk.advance(" ");
      walk.advance(view(lowercased(word(sentence, last).text)));
    }
  }
}

}  // namespace rules
