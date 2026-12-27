#include "indefinite_article.hpp"

#include "rules_text.hpp"
#include "unicode.hpp"

namespace {

std::unordered_set<std::string> load_words(const std::filesystem::path& path) {
  std::unordered_set<std::string> words;
  rules::for_each_entry(path, [&](std::string_view line) {
    const std::string_view word = rules::trim(line);
    words.insert(word.starts_with('*') ? std::string(word.substr(1)) : lowercase(word));
  });
  return words;
}

bool contains(const std::unordered_set<std::string>& words, const std::string& word) {
  return words.contains(word) || words.contains(lowercase(word));
}

}  // namespace

IndefiniteArticles::IndefiniteArticles(const std::filesystem::path& data)
    : words_after_a_(load_words(data / "rules/en/det_a.txt")), words_after_an_(load_words(data / "rules/en/det_an.txt")) {}

IndefiniteArticle IndefiniteArticles::article_for(std::string_view token, bool whitespace_before) const {
  std::string word(token);
  const std::size_t part_end = token.find_first_of("-'");
  const std::string_view first_part = token.substr(0, part_end);
  const bool only_separators = token.find_first_not_of("-'") == token.npos;
  if (!only_separators && first_part != "a" && first_part != "A") word = first_part;
  if (whitespace_before || word != "-") {
    word = ignored_characters_.replace_all(word, "");
    if (word.empty()) return IndefiniteArticle::unknown;
  }
  const bool after_a = contains(words_after_a_, word);
  const bool after_an = contains(words_after_an_, word);
  if (after_a && after_an) return IndefiniteArticle::a_or_an;
  if (after_a) return IndefiniteArticle::a;
  if (after_an) return IndefiniteArticle::an;
  if (rules::is_all_uppercase(word) || rules::is_mixed_case(word)) return IndefiniteArticle::unknown;
  if (an_prefix_.find(token)) return IndefiniteArticle::an;
  const bool starts_with_vowel = std::string_view("aeiouAEIOU").contains(word.front());
  return starts_with_vowel && !a_despite_vowel_.find(token) ? IndefiniteArticle::an : IndefiniteArticle::a;
}
