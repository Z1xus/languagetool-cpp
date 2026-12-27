#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <unordered_map>
#include <vector>

#include "pattern_model.hpp"
#include "pattern_view.hpp"

class PatternIndex {
 public:
  PatternIndex(const PatternTests& tests, std::span<const TokenPattern* const> patterns);

  void trim();

 private:
  friend class PatternCandidates;

  struct Posting {
    std::uint32_t pattern;
    std::uint16_t least;
    std::uint16_t most;
    int neighbor_step;
    ReadingTest neighbor;
  };
  struct TestedPosting {
    SymbolTest test;
    Posting posting;
  };
  using Literals = std::unordered_map<std::uint32_t, std::vector<Posting>>;
  struct Anchors {
    Literals exact;
    Literals folded;
    std::vector<TestedPosting> tested;
    std::vector<std::unique_ptr<std::vector<Posting>>> known;
    std::size_t known_count = 0;
  };

  static const std::vector<Posting>& postings(Anchors& anchors, const SymbolTests& tests, const SymbolRow& row);

  const PatternTests& tests_;
  std::size_t pattern_count_;
  std::vector<std::uint32_t> unanchored_;
  Anchors texts_;
  Anchors lemmas_;
  Anchors tags_;
};

class PatternCandidates {
 public:
  explicit PatternCandidates(PatternIndex& index) : index_(index), pending_(index.pattern_count_ / 64 + 1), starts_(index.pattern_count_) {}

  void collect(const SentenceView& sentence);
  void add_word(const SentenceView& sentence, std::size_t position);
  bool next(std::size_t& pattern) const;
  int next_start(std::size_t pattern, int start, int limit) const;

 private:
  void add(const SentenceView& sentence, const PatternIndex::Posting& posting, int position);

  PatternIndex& index_;
  std::vector<std::uint64_t> pending_;
  std::vector<std::uint64_t> starts_;
  int shift_ = 0;
};
