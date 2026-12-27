#pragma once

#include <algorithm>
#include <cstddef>
#include <span>
#include <vector>

#include "analysis.hpp"
#include "pattern_model.hpp"

struct ReadingView {
  const SymbolRow* lemma = nullptr;
  const SymbolRow* tag = nullptr;
};

struct WordView {
  const Token* token = nullptr;
  const SymbolRow* text = nullptr;
  std::vector<ReadingView> readings;
  std::vector<const SymbolRow*> chunks;
  bool tagged = false;
};

class SentenceView {
 public:
  explicit SentenceView(const PatternTests& tests) : tests_(&tests), unknown_name_(intern("UNKNOWN")) {}

  void assign(const Sentence& sentence);
  void assign_raw(const Sentence& sentence);
  void refresh(std::size_t position);

  const PatternTests& tests() const { return *tests_; }
  std::size_t size() const { return tokens_.size(); }
  const WordView& operator[](std::size_t position) const { return words_[position]; }
  std::span<const Token* const> tokens() const { return tokens_; }
  const SymbolRow& unknown_tag() const { return *unknown_tag_; }
  bool matches(const ReadingTest& test, SymbolTest text, const WordView& word, const ReadingView& reading) const;
  bool matches(const ReadingTest& test, int position) const;

 private:
  void refresh_all();

  const PatternTests* tests_;
  Symbol unknown_name_;
  const SymbolRow* unknown_tag_ = nullptr;
  std::vector<const Token*> tokens_;
  std::vector<WordView> words_;
};

inline bool SentenceView::matches(const ReadingTest& test, SymbolTest text, const WordView& word, const ReadingView& reading) const {
  if (test.spacing != ReadingTest::Spacing::any) {
    const bool spaced = word.token->whitespace_before != Symbol::none;
    if (spaced != (test.spacing == ReadingTest::Spacing::required)) return false;
  }
  if (test.has_text ? tests_->words.matches(text, test.inflected ? *reading.lemma : *word.text) == test.negated : test.negated)
    return false;
  if (!test.has_tag) return true;
  const bool has_tag =
      (!word.tagged && tests_->tags.matches(test.tag, *unknown_tag_)) || (reading.tag && tests_->tags.matches(test.tag, *reading.tag));
  return has_tag != test.tag_negated;
}

inline bool SentenceView::matches(const ReadingTest& test, int position) const {
  if (position < 0 || position >= static_cast<int>(size())) return false;
  const auto& word = words_[position];
  return std::ranges::any_of(word.readings, [&](const ReadingView& reading) { return matches(test, test.text, word, reading); });
}

bool is_real_tag(Symbol tag);
Symbol sentence_end_tag();
Symbol paragraph_end_tag();
