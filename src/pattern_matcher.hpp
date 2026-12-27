#pragma once

#include <utility>
#include <vector>

#include "pattern_forms.hpp"
#include "pattern_view.hpp"

struct PatternMatch {
  int first = -1;
  int last = -1;
  int first_marked = -1;
  int last_marked = -1;
  std::vector<int> positions;
};

class PatternMatcher {
 public:
  PatternMatcher(const SentenceView& sentence, const TokenForms& forms) : sentence_(sentence), forms_(forms) {}

  void immunize(const std::vector<bool>* immunized) { immunized_ = immunized; }
  int start_limit(const TokenPattern& pattern) const;
  bool match_at(const TokenPattern& pattern, int start);
  const PatternMatch& match() const { return match_; }

  bool reading_matches(const PatternElement& element, const WordView& word, const ReadingView& reading) const;

 private:
  struct Gap {
    const PatternElement* previous = nullptr;
    int width = 0;
  };

  bool plain_matches(const ReadingTest& test, const WordView& word, const ReadingView& reading) const {
    return sentence_.matches(test, test.text, word, reading);
  }
  bool hits_next_exception(const PatternElement& element, const WordView& word, const ReadingView& reading) const;
  bool is_stopped(const PatternElement& element, const Gap& gap, int position) const;
  bool word_matches(const PatternElement& element, const Gap& gap, int position);
  bool chunks_match(const PatternElement& element, const WordView& word) const;
  bool is_excepted(const PatternElement& element, int position) const;
  bool later_element_matches(const TokenPattern& pattern, std::size_t index, int width, int position);
  int count_repeats(const PatternElement& element, const Gap& gap, int position, int remaining);
  void resolve(const PatternElement& element);

  const SentenceView& sentence_;
  const TokenForms& forms_;
  const std::vector<bool>* immunized_ = nullptr;
  PatternMatch match_;
  std::vector<std::pair<const PatternElement*, SymbolTest>> resolved_;
  bool stopped_ = false;
};

struct ActionRange {
  int from = 0;
  int count = 0;
  int first_element = 0;
  int end_correction = 0;
};

ActionRange action_range(const TokenPattern& pattern, const PatternMatch& match, std::size_t word_count);
