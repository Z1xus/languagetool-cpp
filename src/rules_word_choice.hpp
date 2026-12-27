#pragma once

#include <array>
#include <unordered_map>

#include "indefinite_article.hpp"
#include "regex.hpp"
#include "rules_text.hpp"

namespace rules {

class ArticleAgreement {
 public:
  explicit ArticleAgreement(const std::filesystem::path& data) : articles_(data) {}
  void check(const Sentence& sentence, std::vector<Match>& matches) const;

 private:
  IndefiniteArticles articles_;
  mutable SymbolMemo<IndefiniteArticle> expected_;
};

class ConfusedWords {
 public:
  explicit ConfusedWords(const std::filesystem::path& data);
  void check(const Sentence& sentence, std::vector<Match>& matches) const;

 private:
  struct Side {
    Regex word;
    std::string differing_part;
    Regex context;
  };
  using WordSet = std::uint64_t;
  WordSet confused_words_in(std::string_view token) const;

  std::vector<std::array<Side, 2>> pairs_;
  std::optional<Regex> any_word_;
  mutable SymbolMemo<WordSet> word_sets_;
};

class SpellingCoherency {
 public:
  explicit SpellingCoherency(const std::filesystem::path& data);
  void check(const Document& document, std::vector<Match>& matches) const;

 private:
  std::unordered_map<Symbol, std::vector<Symbol>> variants_;
};

}  // namespace rules
