#include "multitoken_suggester.hpp"

#include <algorithm>
#include <cstdlib>
#include <numeric>
#include <tuple>
#include <utility>

#include "folding.hpp"
#include "regex.hpp"
#include "rules_text.hpp"
#include "unicode.hpp"

namespace {

using Text = std::u16string;

Text without_spaces(Text text) {
  std::erase(text, u' ');
  return text;
}

std::vector<Text> split_words(const Text& text) {
  std::vector<Text> parts;
  for (std::size_t start = 0; (start = text.find_first_not_of(u' ', start)) != text.npos;) {
    const std::size_t end = std::min(text.find(u' ', start), text.size());
    parts.push_back(text.substr(start, end - start));
    start = end;
  }
  return parts;
}

Text normalized_key(std::string_view phrase) {
  Text key = to_utf16(without_diacritics(lowercase(phrase)));
  std::ranges::replace(key, u'-', u' ');
  return key;
}

std::uint32_t java_hash(const Text& text) {
  std::uint32_t hash = 0;
  for (const char16_t unit : text) hash = hash * 31 + unit;
  return hash ^ hash >> 16;
}

template <typename Entry>
void sort_in_java_map_order(std::vector<Entry>& entries) {
  std::size_t capacity = 16;
  while (entries.size() * 4 > capacity * 3) capacity *= 2;
  std::ranges::stable_sort(entries, {}, [&](const Entry& entry) { return java_hash(entry.key) & (capacity - 1); });
}

void add_once(std::vector<std::string>& phrases, const std::string& phrase) {
  if (!std::ranges::contains(phrases, phrase)) phrases.push_back(phrase);
}

std::string title_case(std::string_view text) {
  std::string out;
  bool starts_word = true;
  for (const char16_t unit : to_utf16(text)) {
    const std::string letter = to_utf8(std::u16string_view(&unit, 1));
    out += starts_word ? uppercase(letter) : lowercase(letter);
    starts_word = unit == u' ' || unit == u'-';
  }
  return out;
}

bool is_known_phrase(const std::vector<std::string>& phrases, std::string_view original) {
  return std::ranges::any_of(phrases, [&](const std::string& phrase) {
    return phrase == original || (phrase == lowercase(phrase) && title_case(phrase) == original);
  });
}

int plain_distance(const Text& first, const Text& second) {
  std::vector<int> row(second.size() + 1);
  std::iota(row.begin(), row.end(), 0);
  for (std::size_t i = 0; i < first.size(); ++i) {
    int diagonal = std::exchange(row[0], static_cast<int>(i) + 1);
    for (std::size_t j = 0; j < second.size(); ++j) {
      const int replaced = diagonal + (first[i] != second[j]);
      diagonal = row[j + 1];
      row[j + 1] = std::min({replaced, row[j] + 1, diagonal + 1});
    }
  }
  return row.back();
}

Text with_similar_letters_merged(Text text) {
  std::ranges::replace(text, u'y', u'i');
  for (std::size_t i = 0; i + 1 < text.size(); ++i) {
    if (text[i] == u'k' && (text[i + 1] == u'o' || text[i + 1] == u'a')) text[i] = u'c';
  }
  return text;
}

bool is_anagram(Text first, Text second) {
  if (first.size() != second.size()) return false;
  std::ranges::sort(first);
  std::ranges::sort(second);
  return first == second;
}

int phrase_distance(const Text& first, const Text& second) {
  if (without_spaces(first) == without_spaces(second)) return 0;
  const int distance =
      std::min(plain_distance(first, second), plain_distance(with_similar_letters_merged(first), with_similar_letters_merged(second)));
  return distance > 0 && is_anagram(first, second) ? 1 : distance;
}

double first_letter_distance(char16_t first, char16_t second) {
  if (first == second) return 0;
  const auto pair = std::minmax(first, second);
  if (pair == std::pair(u's', u'z') || pair == std::pair(u'b', u'v')) return 0.2;
  return pair == std::pair(u'i', u'y') ? 0 : 1;
}

int allowed_distance(const std::vector<Text>& candidate, const std::vector<Text>& phrase, std::size_t phrase_length) {
  double wrong_first_letters = 0;
  if (candidate.size() == 2 && phrase.size() == 2)
    wrong_first_letters = first_letter_distance(candidate[0][0], phrase[0][0]) + first_letter_distance(candidate[1][0], phrase[1][0]);
  std::size_t unequal_length = phrase_length;
  if (candidate.size() == phrase.size() && phrase.size() > 1) {
    for (std::size_t i = 0; i < phrase.size(); ++i) {
      if (candidate[i] == phrase[i]) unequal_length -= phrase[i].size();
    }
  }
  if (unequal_length <= 7) return static_cast<int>(2 - wrong_first_letters);
  return static_cast<int>(2 + 0.25 * static_cast<double>(unequal_length - 7) - 0.6 * wrong_first_letters);
}

std::size_t length_difference(const Text& first, const Text& second) {
  return first.size() > second.size() ? first.size() - second.size() : second.size() - first.size();
}

}  // namespace

std::string spelling_form(std::string_view line) {
  const std::string_view content = rules::without_comment(line);
  if (content.contains('+')) return {};
  const auto columns = rules::split(content, '\t');
  if (columns.size() > 1 && !columns[1].starts_with("NN") && !columns[1].starts_with("JJ")) return {};
  return std::string(rules::trim(columns.front()));
}

MultitokenSuggester::MultitokenSuggester(const std::filesystem::path& data, Misspelled misspelled) : misspelled_(std::move(misspelled)) {
  std::unordered_map<Text, std::vector<std::string>> phrases_by_key;
  for (const auto* name : {"resource/en/multiwords.txt", "resource/spelling_global.txt"}) {
    rules::for_each_entry(data / name, [&](std::string_view line) {
      const std::string phrase = spelling_form(line);
      const Text key = normalized_key(phrase);
      if (!key.contains(u' ')) return;
      add_once(phrases_without_spaces_[without_spaces(key)], phrase);
      auto& phrases = phrases_by_key[key];
      if (phrases.empty()) entries_[key.front()].push_back({key, split_words(key), {}});
      add_once(phrases, phrase);
    });
  }
  for (auto& [letter, entries] : entries_) {
    for (Entry& entry : entries) entry.phrases = std::move(phrases_by_key[entry.key]);
    sort_in_java_map_order(entries);
  }
}

std::vector<std::string> MultitokenSuggester::suggest(std::string_view phrase, bool words_accepted) const {
  static const Regex spaces("\\p{Zs}+");
  const std::string original = spaces.replace_all(phrase, " ");
  const std::string joined = rules::replace_all(rules::replace_all(original, "- ", "-"), " -", "-");
  if (is_split_error(joined)) return {};

  const Text key = normalized_key(joined);
  std::vector<Candidate> candidates;
  if (const auto found = phrases_without_spaces_.find(without_spaces(key)); found != phrases_without_spaces_.end()) {
    if (is_known_phrase(found->second, original)) return {};
    for (const std::string& known : found->second) candidates.push_back({known, 0});
  } else {
    find_similar(key, candidates);
  }
  if (candidates.empty()) return {};

  std::ranges::stable_sort(candidates, {}, &Candidate::weight);
  const int best = candidates.front().weight;
  if (words_accepted && (best > 1 || uppercase(candidates.front().text) == original)) return {};
  std::vector<std::string> suggestions;
  for (Candidate& candidate : candidates) {
    if (candidate.weight == best && !std::ranges::contains(suggestions, candidate.text)) suggestions.push_back(std::move(candidate.text));
  }
  return suggestions;
}

bool MultitokenSuggester::is_split_error(const std::string& phrase) const {
  const std::vector<Text> parts = split_words(to_utf16(phrase));
  if (parts.size() != 2 || rules::is_capitalized(to_utf8(parts[1]))) return false;
  const auto both_accepted = [&](const Text& first, const Text& second) {
    return !misspelled_(to_utf8(first)) && !misspelled_(to_utf8(second));
  };
  const auto& [first, second] = std::tie(parts[0], parts[1]);
  return both_accepted(first.substr(0, first.size() - 1), first.back() + second) || both_accepted(first + second.front(), second.substr(1));
}

void MultitokenSuggester::find_similar(const Text& key, std::vector<Candidate>& candidates) const {
  constexpr std::size_t max_length_difference = 3;
  constexpr std::size_t min_length_of_inexact_match = 7;
  constexpr std::size_t enough_exact_matches = 2;
  if (key.empty()) return;
  const auto same_letter = entries_.find(key.front());
  if (same_letter == entries_.end()) return;

  const std::vector<Text> parts = split_words(key);
  for (const Entry& entry : same_letter->second) {
    if (length_difference(entry.key, key) > max_length_difference) continue;
    const bool by_word = entry.parts.size() == parts.size() && parts.size() > 1;
    const std::size_t comparisons = by_word ? parts.size() : 1;
    int total = 0;
    bool too_different = false;
    for (std::size_t i = 0; i < comparisons && !too_different; ++i) {
      const int limit = parts[i].size() > 5 && entry.parts[i].size() > 4 ? 2 : 1;
      const Text& known = by_word ? entry.parts[i] : entry.key;
      const Text& written = by_word ? parts[i] : key;
      if (by_word && length_difference(known, written) > static_cast<std::size_t>(limit)) {
        too_different = true;
        break;
      }
      const int distance = phrase_distance(known, written);
      too_different = distance > limit;
      total += distance;
    }
    if (too_different) continue;
    if (total > 0 && (entry.key.size() < min_length_of_inexact_match || total > allowed_distance(entry.parts, parts, key.size()))) continue;
    for (const std::string& phrase : entry.phrases) candidates.push_back({phrase, total});
    if (total == 0 && candidates.size() == enough_exact_matches) return;
  }
}
