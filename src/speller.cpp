#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <unordered_map>
#include <unordered_set>

#include "dictionary.hpp"
#include "folding.hpp"
#include "multitoken_suggester.hpp"
#include "rules_text.hpp"
#include "spelling_search.hpp"
#include "unicode.hpp"

namespace {

constexpr std::size_t max_word_length = 250;
constexpr std::size_t max_searched_length = 49;
constexpr std::size_t max_cached_words = 2000;
constexpr int max_distance = 3;

std::string replacement_pairs(const std::filesystem::path& path) {
  constexpr std::string_view property = "fsa.dict.speller.replacement-pairs=";
  std::string pairs;
  rules::for_each_entry(path, [&](std::string_view line) {
    if (line.starts_with(property)) pairs = line.substr(property.size());
  });
  return pairs;
}

std::vector<std::u16string> plain_words(const std::filesystem::path& data) {
  std::vector<std::u16string> words{u"LanguageTool"};
  for (const auto* name : {"en/hunspell/spelling.txt", "en/hunspell/spelling_custom.txt", "spelling_global.txt", "en/multiwords.txt",
                           "en/hunspell/spelling_en-US.txt"}) {
    rules::for_each_entry(data / "resource" / name, [&](std::string_view line) {
      if (const std::string form = spelling_form(line); !form.empty()) words.push_back(to_utf16(form));
    });
  }
  return words;
}

bool misspelled_in(const Lexicon& lexicon, std::string_view word) {
  if (word.empty() || word == "LanguageTool" || word == "LanguageTooler") return false;
  if ((utf16_length(word) == 1 && !rules::is_letter(word)) || rules::contains_digit(word)) return false;
  if (lexicon.contains(word)) return false;
  if (rules::is_mixed_case(word)) return true;
  const std::string lower = lowercase(word);
  return !lexicon.contains(lower) && !(rules::is_all_uppercase(word) && lexicon.contains(uppercase_first(lower)));
}

int frequency_in(const Lexicon& lexicon, const std::string& word) {
  const int frequency = lexicon.frequency(word).value_or(0);
  return frequency > 0 ? frequency : lexicon.frequency(lowercase(word)).value_or(0);
}

void append_split_words(const Lexicon& lexicon, const std::string& word, std::vector<Suggestion>& suggestions) {
  if (lexicon.contains(word)) return;
  const std::u16string units = to_utf16(word);
  for (std::size_t split = 1; split < units.size(); ++split) {
    const std::string first = to_utf8(units.substr(0, split));
    const std::string second = to_utf8(units.substr(split));
    const auto accepts = [&](const std::string& part, bool capitalized) {
      return lexicon.contains(part) || (capitalized && lexicon.contains(lowercase(part)));
    };
    if (accepts(first, rules::starts_with_uppercase(first)) && accepts(second, rules::is_capitalized(second))) {
      std::string text = first + " " + second;
      const int weight = suggestion_weight(1, lexicon.frequency(text).value_or(0));
      suggestions.push_back({std::move(text), weight});
    }
  }
}

template <typename Convert>
void convert_case(std::vector<Suggestion>& suggestions, std::string_view word, Convert convert) {
  std::unordered_set<std::string> seen;
  std::erase_if(suggestions, [&](Suggestion& suggestion) {
    if (std::string converted = convert(suggestion.text); converted != word && !rules::is_mixed_case(suggestion.text))
      suggestion.text = std::move(converted);
    return !seen.insert(suggestion.text).second;
  });
}

}  // namespace

struct Speller::State {
  explicit State(const std::filesystem::path& data, MultitokenSuggester::Misspelled misspelled)
      : dictionary(Lexicon::from(Automaton(data / "resource/en/hunspell/en_US.dict"), Lexicon::Frequencies::included)),
        word_lists(Lexicon::from(plain_words(data))),
        replacements(replacement_pairs(data / "resource/en/hunspell/en_US.info")),
        multitokens(data, std::move(misspelled)) {}

  std::vector<Suggestion> suggest_from(const Lexicon& lexicon, const std::string& word, int distance) const {
    const std::size_t length = utf16_length(word);
    if (length > max_word_length) return {};
    std::vector<Suggestion> suggestions;
    if (length <= max_searched_length && !lexicon.contains(word))
      suggestions = SpellingSearch(lexicon, replacements, distance).similar_words(word);
    append_split_words(lexicon, word, suggestions);
    if (rules::is_all_uppercase(word)) {
      convert_case(suggestions, word, uppercase);
    } else if (rules::starts_with_uppercase(word)) {
      convert_case(suggestions, word, uppercase_first);
    }
    return suggestions;
  }

  std::vector<std::string> suggest(const std::string& word, int distance) const {
    std::vector<Suggestion> merged = suggest_from(dictionary, word, distance);
    merged.append_range(suggest_from(word_lists, word, distance));
    remove_repeated(merged, word);
    std::ranges::stable_sort(merged, {}, &Suggestion::weight);
    std::vector<std::string> words;
    for (Suggestion& suggestion : merged) words.push_back(std::move(suggestion.text));
    return words;
  }

  Lexicon dictionary;
  Lexicon word_lists;
  ReplacementPairs replacements;
  MultitokenSuggester multitokens;
  mutable std::array<std::unordered_map<std::string, std::vector<std::string>>, max_distance> suggestions;
};

Speller::Speller(const std::filesystem::path& data)
    : state_(std::make_unique<State>(data, [this](std::string_view word) { return misspelled(word); })) {}
Speller::~Speller() = default;

bool Speller::misspelled(std::string_view word) const {
  if (!misspelled_as_one_word(word)) return false;
  if (!word.contains('-')) return true;
  return std::ranges::any_of(rules::split(word, '-'), [&](const std::string& part) { return misspelled_as_one_word(part); });
}

bool Speller::misspelled_as_one_word(std::string_view word) const {
  return misspelled_in(state_->dictionary, word) && misspelled_in(state_->word_lists, word);
}

int Speller::frequency(std::string_view word) const { return frequency_in(state_->dictionary, std::string(word)); }

std::vector<std::string> Speller::suggest(std::string_view word, int max_distance) const {
  auto& cache = state_->suggestions.at(static_cast<std::size_t>(max_distance) - 1);
  std::string key(word);
  if (const auto known = cache.find(key); known != cache.end()) return known->second;
  if (cache.size() >= max_cached_words) cache.clear();
  return cache.emplace(key, state_->suggest(key, max_distance)).first->second;
}

std::vector<std::string> Speller::suggest_multitoken(std::string_view phrase, bool words_accepted) const {
  return state_->multitokens.suggest(phrase, words_accepted);
}
