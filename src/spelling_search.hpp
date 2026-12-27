#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "automaton.hpp"

class Lexicon {
 public:
  using Node = std::uint32_t;
  enum class Frequencies { absent, included };

  struct Arc {
    char16_t letter;
    char16_t folded;
    Node target : 25;
    std::uint32_t frequency : 5;
    std::uint32_t word : 1;
    std::uint32_t last : 1;
  };

  static Lexicon from(const Automaton& dictionary, Frequencies frequencies);
  static Lexicon from(std::vector<std::u16string> words);

  std::optional<int> frequency(std::string_view word) const;
  bool contains(std::string_view word) const { return frequency(word).has_value(); }
  const Arc* first_arc(Node node) const { return node == 0 ? nullptr : &arcs_[node]; }
  Node root() const { return root_; }

 private:
  class Flattener;

  std::vector<Arc> arcs_{Arc{}};
  Node root_ = 0;
};

class ReplacementPairs {
 public:
  struct Replacement {
    std::u16string target;
    std::vector<std::u16string> sources;
  };

  ReplacementPairs() = default;
  explicit ReplacementPairs(std::string_view description);

  const std::vector<Replacement>& by_letter() const { return by_letter_; }
  const std::vector<Replacement>& by_letter_pair() const { return by_letter_pair_; }
  std::vector<std::u16string> respellings(const std::u16string& word) const;

 private:
  void collect_respellings(const std::u16string& word, std::size_t from, int depth, std::vector<std::u16string>& words) const;

  std::vector<Replacement> by_letter_;
  std::vector<Replacement> by_letter_pair_;
  std::vector<std::pair<std::u16string, std::vector<std::u16string>>> to_text_;
};

struct Suggestion {
  std::string text;
  int weight;
};

class SpellingSearch {
 public:
  SpellingSearch(const Lexicon& lexicon, const ReplacementPairs& replacements, int max_distance);

  std::vector<Suggestion> similar_words(std::string_view word);

 private:
  using LetterSet = std::uint64_t;
  static constexpr LetterSet any_letter = ~LetterSet{0};
  static constexpr int max_word_length = 120;
  static constexpr int max_supported_distance = 3;
  static constexpr int row_length = max_word_length + 2;

  struct LetterReplacement {
    char16_t letter;
    int length;
  };
  struct LetterPairReplacement {
    char16_t first;
    char16_t second;
    int length;
  };
  struct Position {
    std::vector<LetterReplacement> by_letter;
    std::vector<LetterPairReplacement> by_letter_pair;
    LetterSet nearby_letters = 0;
  };

  int& distance_at(int i, int j) { return distances_[static_cast<std::size_t>((j - i + max_distance_ + 1) * row_length + j)]; }
  void prepare(std::u16string word);
  void search(int depth, Lexicon::Node node, int word_index, int candidate_index, LetterSet possible_letters);
  LetterSet letters_within_distance(int depth, int word_index, int candidate_index);
  bool ends_candidate(const Lexicon::Arc& arc, int word_index) const;
  void accept(const Lexicon::Arc& arc, int candidate_index, int distance);
  int edit_distance(int i, int j, int word_index, int candidate_index);
  int cut_off_distance(int depth, int word_index, int candidate_index);
  int replaced_by_letter(const Position& position, int candidate_index) const;
  int replaced_by_letter_pair(const Position& position, int candidate_index) const;

  const Lexicon& lexicon_;
  const ReplacementPairs& replacements_;
  int max_distance_;
  int allowed_distance_;
  std::u16string word_;
  std::u16string folded_word_;
  int word_length_ = 0;
  std::vector<Position> positions_;
  std::array<char16_t, max_word_length + 1> candidate_;
  std::array<char16_t, max_word_length + 1> folded_candidate_;
  std::array<int, (2 * max_supported_distance + 3) * row_length> distances_{};
  std::vector<Suggestion> found_;
};

int suggestion_weight(int distance, int frequency);
void remove_repeated(std::vector<Suggestion>& suggestions, std::string_view word);
