#pragma once

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "analysis.hpp"

class Tagger {
 public:
  explicit Tagger(const std::filesystem::path& data);
  ~Tagger();
  std::vector<Reading> tag(Symbol word) const;
  std::vector<std::string> similar_words(std::string_view word) const;

 private:
  struct State;
  std::unique_ptr<State> state_;
};

class Synthesizer {
 public:
  enum class TagMatch { exact, regex };
  explicit Synthesizer(const std::filesystem::path& data);
  ~Synthesizer();
  std::vector<std::string> synthesize(Symbol token, Reading reading, std::string_view tag, TagMatch mode) const;

 private:
  struct State;
  std::unique_ptr<State> state_;
};

class Speller {
 public:
  explicit Speller(const std::filesystem::path& data);
  ~Speller();
  bool misspelled(std::string_view word) const;
  bool misspelled_as_one_word(std::string_view word) const;
  int frequency(std::string_view word) const;
  std::vector<std::string> suggest(std::string_view word, int max_distance = 1) const;
  std::vector<std::string> suggest_multitoken(std::string_view phrase, bool words_accepted) const;

 private:
  struct State;
  std::unique_ptr<State> state_;
};
