#include "rules_replacements.hpp"

#include "regex.hpp"
#include "unicode.hpp"

namespace rules {

namespace {

constexpr std::size_t longest_phrase = 20;
constexpr int gramme_priority = -49;

std::map<std::string, std::vector<std::string>> load_phrases(const std::vector<std::filesystem::path>& files) {
  std::map<std::string, std::vector<std::string>> phrases;
  for (const auto& file : files) {
    for_each_entry(file, [&](std::string_view line) {
      const auto entry = without_comment(line);
      const auto separator = entry.find('=');
      if (separator == std::string_view::npos) return;
      const auto suggestions = split(entry.substr(separator + 1, entry.find('\t') - separator - 1), '|');
      for (const auto& phrase : split(entry.substr(0, separator), '|')) phrases.insert_or_assign(lowercase(phrase), suggestions);
    });
  }
  return phrases;
}

std::string first_part(std::string_view text) { return std::string(text.substr(0, text.find(' '))); }

bool is_number_or_mark(Symbol text) {
  static SymbolMemo<bool> memo;
  return memo.get(text, [](std::string_view word) {
    static const Regex mark("[\\p{P}']|[^\\p{L}]");
    return contains_digit(word) || mark.matches(word);
  });
}

std::string original_phrase(const Sentence& sentence, std::size_t first, std::size_t last) {
  std::string phrase(view(word(sentence, first).text));
  for (auto i = first + 1; i <= last; ++i) {
    if (preceded_by_whitespace(word(sentence, i))) phrase += ' ';
    phrase += view(word(sentence, i).text);
  }
  return phrase;
}

}  // namespace

PhraseReplacements::PhraseReplacements(std::string rule, int priority, const std::vector<std::filesystem::path>& files)
    : rule_(std::move(rule)), priority_(priority), phrases_(load_phrases(files)) {}

void PhraseReplacements::check(const Sentence& sentence, std::vector<Match>& matches) const {
  const auto count = word_count(sentence);
  const auto own_matches = matches.size();
  std::size_t text_start = 1;
  while (text_start < count && is_number_or_mark(word(sentence, text_start).text)) ++text_start;

  std::vector<Hit> hits;
  for (auto first = text_start; first < count; ++first) {
    hits.clear();
    auto walk = phrases_.start(lowercased(word(sentence, first).text));
    for (auto last = first; !walk.finished();) {
      if (const auto* phrase = walk.phrase()) hits.push_back({phrase, last});
      if (++last == count || last - first == longest_phrase) break;
      if (preceded_by_whitespace(word(sentence, last))) walk.advance(" ");
      walk.advance(view(lowercased(word(sentence, last).text)));
    }
    std::ranges::stable_partition(hits, [](const Hit& hit) { return hit.phrase->first.contains(' '); });
    for (const Hit& hit : hits) replace(sentence, first, first == text_start, hit, own_matches, matches);
  }
}

void PhraseReplacements::replace(const Sentence& sentence, std::size_t first, bool starts_text, const Hit& hit, std::size_t own_matches,
                                 std::vector<Match>& matches) const {
  const auto from = sentence.offset + word(sentence, first).start;
  const auto to = sentence.offset + word(sentence, hit.last).end;
  const bool has_previous = matches.size() > own_matches;
  if (has_previous && matches.back().from <= from && matches.back().to >= to) return;

  const auto original = original_phrase(sentence, first, hit.last);
  const auto& replacements = hit.phrase->second;
  const bool keeps_case = std::ranges::any_of(replacements, [](const std::string& text) { return is_camel_case(first_part(text)); });
  const bool capitalizes = !keeps_case && (starts_text || is_capitalized(first_part(original)));
  const bool all_uppercase = is_all_uppercase(original);
  std::vector<std::string> suggestions;
  for (const auto& replacement : replacements) {
    const auto suggestion = all_uppercase ? uppercase(replacement) : capitalizes ? uppercase_first(replacement) : replacement;
    if (suggestion == original) return;
    if (replacement != original && !std::ranges::contains(suggestions, suggestion)) suggestions.push_back(suggestion);
  }
  if (suggestions.empty()) return;

  auto id = specific_id(rule_, original);
  const bool is_gramme = rule_ == "EN_SIMPLE_REPLACE" && (id.ends_with("GRAMME") || id.ends_with("GRAMMES"));
  if (has_previous && matches.back().from >= from && matches.back().to <= to) matches.pop_back();
  matches.push_back({std::move(id), from, to, std::move(suggestions), is_gramme ? gramme_priority : priority_});
}

Contractions::Contractions(const std::filesystem::path& data) {
  for_each_entry(data / "rules/en/contractions.txt", [&](std::string_view line) {
    const auto separator = line.find('=');
    if (separator == std::string_view::npos) return;
    const auto corrections = split(line.substr(separator + 1), '|');
    for (const auto& wrong : split(line.substr(0, separator), '|')) corrections_.insert_or_assign(intern(wrong), corrections);
  });
}

void Contractions::check(const Sentence& sentence, std::vector<Match>& matches) const {
  for (std::size_t i = 1; i < word_count(sentence); ++i) {
    const Token& token = word(sentence, i);
    if (token.immunized || token.ignored_by_speller) continue;
    const auto entry = corrections_.find(token.text);
    if (entry == corrections_.end()) continue;
    auto suggestions = entry->second;
    const auto text = view(token.text);
    if (is_all_uppercase(text)) std::ranges::transform(suggestions, suggestions.begin(), uppercase);
    if (const auto same = std::ranges::find(suggestions, text); same != suggestions.end()) suggestions.erase(same);
    if (suggestions.empty()) continue;
    matches.push_back({"EN_CONTRACTION_SPELLING", sentence.offset + token.start, sentence.offset + token.end, std::move(suggestions), 0});
  }
}

}  // namespace rules
