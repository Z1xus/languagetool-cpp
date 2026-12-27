#include "rules_punctuation.hpp"

#include <algorithm>

#include "regex.hpp"
#include "rules_text.hpp"

namespace rules {

namespace {

bool is_quote(std::string_view text) {
  return text == "'" || text == "\"" || text == "’" || text == "”" || text == "“" || text == "«" || text == "»";
}

bool is_domain_or_file_extension(std::string_view text) {
  static const Regex domain("com|org|net|int|edu|gov|mil|[a-z]{2}", Regex::Case::insensitive);
  static const Regex file_extension("([a-z]{3,4}|[A-Z]{3,4}|ai|mp[34]|MP[34])(-[^\\n\\r\\x{85}\\x{2028}\\x{2029}]+)?");
  return domain.matches(text) || file_extension.matches(text);
}

bool starts_with_digit_or_dot(std::string_view text) {
  static const Regex digit_or_dot("^(?![\\x{10000}-\\x{10FFFF}])[.\\p{Nd}]");
  return digit_or_dot.find(text);
}

bool may_stand_after_space(const std::vector<Token>& tokens, std::size_t dot) {
  static const Regex letters("[a-zA-Z]+");
  if (dot + 1 == tokens.size()) return false;
  const auto next = view(tokens[dot + 1].text);
  if (is_domain_or_file_extension(next) || starts_with_digit_or_dot(next)) return true;
  return dot + 2 < tokens.size() && next == "/" && letters.matches(view(tokens[dot + 2].text));
}

bool is_space(const Token& token) {
  const auto text = view(token.text);
  return token.whitespace && !text.contains("\u200B") && !text.contains("\uFEFF") && !text.contains("\u2060") && !token.linebreak;
}

bool is_removable_space(const Token& token) { return is_space(token) && view(token.text) != "\t"; }

std::size_t after_removable_spaces(const std::vector<Token>& tokens, std::size_t position) {
  while (position < tokens.size() && is_removable_space(tokens[position])) ++position;
  return position;
}

std::uint32_t previous_character(std::string_view text, std::uint32_t position) {
  if (position == 0) return 0;
  do --position;
  while (position > 0 && (static_cast<unsigned char>(text[position]) & 0xC0) == 0x80);
  return position;
}

bool is_one_space(std::string_view text) { return text == "\u00A0" || (text.size() == 1 && trim(text).empty()); }

}  // namespace

void check_comma_whitespace(const Sentence& sentence, std::vector<Match>& matches) {
  static const Symbol comma = intern(",");
  static const Symbol dot = intern(".");
  const auto& tokens = sentence.tokens;
  const auto report = [&](std::size_t first, std::size_t last, std::vector<std::string> suggestions) {
    const auto from = tokens[first].start;
    const auto to = tokens[last].end;
    const bool unchanged = to < sentence.text.size() && sentence.text.substr(from, to - from) == suggestions.front();
    if (tokens[last].immunized || unchanged) return;
    matches.push_back({"COMMA_PARENTHESIS_WHITESPACE", sentence.offset + from, sentence.offset + to, std::move(suggestions), 0});
  };

  bool after_space = true;
  for (std::size_t i = 1; i < tokens.size(); ++i) {
    const auto text = view(tokens[i].text);
    const auto previous = view(tokens[i - 1].text);
    const auto before_previous = i > 1 ? view(tokens[i - 2].text) : std::string_view();
    const auto next = i + 1 < tokens.size() ? view(tokens[i + 1].text) : std::string_view();
    const bool space = tokens[i].whitespace && text != "\u200B";
    if (space && previous.starts_with('(')) {
      report(i - 1, i, {std::string(previous)});
    } else if (space && before_previous == " " && is_quote(previous)) {
      report(i - 2, i, {std::string(previous) + " ", " " + std::string(previous)});
    } else if (!space && tokens[i - 1].text == comma && !is_quote(text) && text != "-" && text != "," && before_previous != "," &&
               !contains_digit(before_previous) && !contains_digit(text)) {
      report(i - 1, i, {", " + std::string(text)});
    } else if (after_space && text.starts_with(')')) {
      report(i - 1, i, {std::string(text)});
    } else if (after_space && tokens[i].text == comma && next != ",") {
      report(i - 1, i, {i + 1 < tokens.size() && !tokens[i + 1].whitespace ? ", " : ","});
    } else if (after_space && tokens[i].text == dot && !may_stand_after_space(tokens, i)) {
      report(i - 1, i, {"."});
    }
    after_space = space;
  }
}

void check_double_punctuation(const Sentence& sentence, std::vector<Match>& matches) {
  static const Symbol comma = intern(",");
  static const Symbol dot = intern(".");
  const auto report = [&](const Token& token, std::vector<std::string> suggestions) {
    const auto from = previous_character(sentence.text, token.start);
    matches.push_back({"DOUBLE_PUNCTUATION", sentence.offset + from, sentence.offset + token.start + 1, std::move(suggestions), 0});
  };

  int dots = 0;
  int commas = 0;
  for (std::size_t i = 1; i < sentence.words.size(); ++i) {
    const Token& token = word(sentence, i);
    dots = token.text == dot ? dots + 1 : 0;
    commas = token.text == comma ? commas + 1 : 0;
    if (dots != 2 && commas != 2) continue;
    const auto next = i + 1 < sentence.words.size() ? view(word(sentence, i + 1).text) : std::string_view();
    const auto before_previous = view(word(sentence, i - 2).text);
    if (dots == 2) {
      const bool part_of_ellipsis_or_path = next == "." || next == "…" || next == "/" || next == "\\";
      const bool after_sentence_end = before_previous == "?" || before_previous == "!" || before_previous == "…" || before_previous == ".";
      if (part_of_ellipsis_or_path || after_sentence_end) continue;
      report(token, {".", "…"});
      dots = 0;
    } else if (next != ",") {
      report(token, {","});
      commas = 0;
    }
  }
}

void check_multiple_whitespace(const Document& document, std::vector<Match>& matches) {
  for (const Sentence& sentence : document.sentences) {
    const auto& tokens = sentence.tokens;
    for (std::size_t i = 1; i < tokens.size(); ++i) {
      if (!tokens[i].whitespace) continue;
      if (is_space(tokens[i])) {
        const std::size_t first = i;
        i = after_removable_spaces(tokens, i + 1) - 1;
        if (i == first) continue;
        const auto suggestion = std::string(view(tokens[first].text));
        matches.push_back({"WHITESPACE_RULE", sentence.offset + tokens[first].start, sentence.offset + tokens[i].end, {suggestion}, 0});
      } else if (tokens[i].linebreak) {
        i = after_removable_spaces(tokens, i + 1);
      }
    }
  }
}

void check_sentence_whitespace(const Document& document, std::vector<Match>& matches) {
  bool separated = true;
  for (const Sentence& sentence : document.sentences) {
    if (!separated && sentence.tokens.size() > 1) {
      const Token& first = sentence.tokens[1];
      matches.push_back(
          {"SENTENCE_WHITESPACE", sentence.offset, sentence.offset + first.end - first.start, {" " + std::string(view(first.text))}, 0});
    }
    separated = is_one_space(view(sentence.tokens.back().text));
  }
}

}  // namespace rules
