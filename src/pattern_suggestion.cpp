#include "pattern_suggestion.hpp"

#include <algorithm>
#include <ranges>

#include "rules_text.hpp"
#include "unicode.hpp"

namespace {

constexpr std::string_view suggestion_start = "<suggestion>";
constexpr std::string_view suggestion_end = "</suggestion>";
constexpr std::string_view spelling_check_mark = "<pleasespellme/>";

bool is_digit(char character) { return character >= '0' && character <= '9'; }

void replace_every(std::string& text, std::string_view searched, std::string_view replacement, std::size_t from = 0) {
  for (auto found = text.find(searched, from); found != std::string::npos; found = text.find(searched, found + replacement.size())) {
    text.replace(found, searched.size(), replacement);
  }
}

std::size_t find_reference(std::string_view text, std::size_t from) {
  const auto found = text.find('\\', from);
  const bool numbered = found != std::string_view::npos && found + 1 < text.size() && is_digit(text[found + 1]) && text[found + 1] != '0';
  return numbered ? found : std::string_view::npos;
}

std::string join_without_extra_space(std::string_view left, std::string_view right) {
  constexpr std::string_view closing = " \t\n\r\f\v,:;.!?";
  const bool closes = right.starts_with(suggestion_end) || (!right.empty() && closing.contains(right.front()) && !right.contains('\n'));
  if (left.ends_with(' ') && closes) {
    left.remove_suffix(1);
  } else if (left.ends_with("suggestion>") && right.starts_with(' ')) {
    right.remove_prefix(1);
  }
  return std::string(left).append(right);
}

std::string join_alternatives(const std::vector<std::string>& forms, std::string_view left, std::string_view right) {
  const auto last_start = left.rfind(suggestion_start);
  const auto first_end = left.find(suggestion_end);
  const auto content = last_start == std::string_view::npos ? left.size() : last_start + suggestion_start.size();
  const auto prefix = left.substr(content);
  const auto suffix_end = right.find(suggestion_end);
  const auto suffix = suffix_end == std::string_view::npos ? std::string_view() : right.substr(0, suffix_end);
  const bool separated = last_start != std::string_view::npos && (first_end == std::string_view::npos || first_end < last_start);

  std::string joined(left.substr(0, content));
  for (std::size_t i = 0; i < forms.size(); ++i) {
    joined.append(prefix).append(forms[i]).append(suffix);
    if (separated && i + 1 < forms.size()) joined.append(suggestion_end).append(", ").append(suggestion_start);
  }
  return joined.append(right.substr(suffix.size()));
}

void drop_misspelled(std::string& text) {
  if (!text.contains(spelling_check_mark)) return;
  static const Regex misspelled("<suggestion><pleasespellme/>[^<>()]*?(\\([^<>()]*?\\)|<mistake/>)[^<>()]*?</suggestion>");
  text = misspelled.replace_all(text, "");
  replace_every(text, "<suggestion><pleasespellme/>", suggestion_start);
}

bool converts_leading_word(const SuggestionText& text) {
  auto content = text.text.find(suggestion_start) + suggestion_start.size();
  if (text.text.contains(spelling_check_mark)) content += spelling_check_mark.size();
  if (content >= text.text.size() || text.text[content] != '\\') return false;
  return std::ranges::any_of(text.references, [](const TokenReference& reference) {
    return !reference.message_only && reference.conversion != TokenReference::CaseConversion::none;
  });
}

bool is_shouted(std::span<const Token* const> words) {
  static const Regex letter("\\p{L}");
  return std::ranges::all_of(words, [](const Token* word) { return rules::is_all_uppercase(view(word->text)); }) &&
         std::ranges::any_of(words, [](const Token* word) { return letter.find(view(word->text)); });
}

SuggestionCase suggestion_case(const GrammarRule& rule, const MatchedWords& matched, int marked) {
  const auto words = matched.words;
  const int first = std::min(marked, static_cast<int>(words.size()) - 1);
  const bool preserves = !converts_leading_word(rule.message) && !converts_leading_word(rule.suggestions);
  const auto text = view(words[first]->text);
  SuggestionCase result;
  if (preserves && first <= matched.match.last && is_shouted(words.subspan(first, matched.match.last + 1 - first))) {
    result.all_uppercase = matched.match.last > first || utf16_length(text) - std::ranges::count(text, '\'') > 1;
  }
  result.starts_uppercase = preserves && rules::starts_with_uppercase(text);
  if (words[first]->sentence_start && marked + 1 < static_cast<int>(words.size())) {
    result.starts_uppercase = rules::starts_with_uppercase(view(words[marked + 1]->text));
  }
  return result;
}

}  // namespace

int MatchedWords::offset_before_marker(int start_correction) const {
  if (start_correction <= 0) return 0;
  int offset = -1;
  for (const int position : match.positions | std::views::take(start_correction + 1)) offset += position;
  return offset;
}

std::vector<std::string> extract_suggestions(std::string_view text, std::string_view original, SuggestionCase letter_case) {
  std::vector<std::string> suggestions;
  auto start = text.find(suggestion_start);
  while (start != std::string_view::npos) {
    const auto end = text.find(suggestion_end, start);
    const auto content = start + suggestion_start.size();
    if (end == std::string_view::npos || content > end) break;
    std::string suggestion(text.substr(content, end - content));
    start = end + suggestion_end.size();
    if (suggestion.contains(misspelled_mark)) continue;
    if (letter_case.all_uppercase && (suggestion.contains(' ') || !rules::is_mixed_case(suggestion))) {
      if (auto shouted = uppercase(suggestion); shouted != original) suggestion = std::move(shouted);
    } else if (letter_case.starts_uppercase) {
      suggestion = uppercase_first(suggestion);
    }
    if (!std::ranges::contains(suggestions, suggestion)) suggestions.push_back(std::move(suggestion));
    start = text.find(suggestion_start, start);
  }
  return suggestions;
}

std::string SuggestionWriter::expand(const SuggestionText& template_text, const MatchedWords& matched) const {
  const auto& references = template_text.references;
  const auto& positions = matched.match.positions;
  const int word_count = static_cast<int>(matched.words.size());
  std::string text = template_text.text;
  std::vector<std::pair<int, std::size_t>> used;
  std::size_t processed = 0;
  std::size_t counter = 0;
  for (auto found = find_reference(text, 0); found != std::string::npos; found = find_reference(text, processed)) {
    std::size_t end = found + 1;
    int number = 0;
    while (end < text.size() && is_digit(text[end])) number = std::min(number * 10 + (text[end++] - '0'), word_count + 10000);
    int position = matched.match.first - 1;
    for (const int step : positions | std::views::take(number)) position += step;
    if (references.empty()) {
      const auto word = view(matched.words[std::clamp(position, 0, word_count - 1)]->text);
      const auto mark = text.substr(found, end - found);
      const auto last = text.rfind(mark);
      replace_every(text, mark, word, processed);
      processed = std::min(last + word.size(), text.size());
      continue;
    }
    std::size_t selected = counter;
    if (counter < references.size()) {
      used.emplace_back(number, counter);
    } else {
      const auto earlier = std::ranges::find(used.rbegin(), used.rend(), number, &std::pair<int, std::size_t>::first);
      selected = earlier == used.rend() ? 0 : earlier->second;
    }
    ++counter;
    std::vector<std::string> forms{""};
    if (number > static_cast<int>(positions.size()) || positions[number - 1] != 0) {
      const int next_step = number < static_cast<int>(positions.size()) ? positions[number] : -position - 1;
      forms = forms_.forms(references[selected], matched.words, position, next_step);
    }
    const std::string left = text.substr(0, found);
    const std::string right = text.substr(end);
    if (forms.size() != 1) {
      text = join_alternatives(forms, left, right);
    } else if (forms[0].empty()) {
      text = join_without_extra_space(left, right);
      processed = std::min(left.size(), text.size());
    } else {
      text = left + forms[0] + right;
      processed = left.size() + forms[0].size();
    }
  }
  drop_misspelled(text);
  return text;
}

std::optional<Match> SuggestionWriter::write(const GrammarRule& rule, const MatchedWords& matched) const {
  std::string message = expand(rule.message, matched);
  const std::string extra = expand(rule.suggestions, matched);
  const auto words = matched.words;
  const auto& match = matched.match;

  const int first = match.first_marked == -1 ? match.first : match.first_marked;
  const int last = std::min(match.last_marked == -1 ? match.last : match.last_marked, static_cast<int>(words.size()) - 1);
  const bool starts_with_comma = message.contains("<suggestion>,") || extra.contains("<suggestion>,");
  const auto from = first >= 1 && starts_with_comma ? words[first - 1]->end : words[first]->start;
  const auto to = words[last]->end;
  const bool lost_suggestions =
      message.contains(spelling_check_mark) && !message.contains(suggestion_start) && !extra.contains(suggestion_start);
  if (from >= to || lost_suggestions) return std::nullopt;

  replace_every(message, spelling_check_mark, "");
  replace_every(message, misspelled_mark, "");
  const auto letter_case = suggestion_case(rule, matched, match.first + matched.offset_before_marker(rule.pattern.start_correction));
  const auto original = matched.sentence.text.substr(from, to - from);
  const auto offset = matched.sentence.offset;
  return Match{rule.full_id, offset + from, offset + to, extract_suggestions(message + extra, original, letter_case), rule.priority};
}
