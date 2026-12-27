#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "symbol.hpp"

struct Reading {
  Symbol lemma = Symbol::none;
  Symbol tag = Symbol::none;
  bool operator==(const Reading&) const = default;
};

struct Token {
  Symbol text = Symbol::none;
  std::uint32_t start = 0;
  std::uint32_t end = 0;
  Symbol whitespace_before = Symbol::none;
  bool whitespace = false;
  bool linebreak = false;
  bool sentence_start = false;
  bool sentence_end = false;
  bool paragraph_end = false;
  bool immunized = false;
  bool ignored_by_speller = false;
  bool typographic_apostrophe = false;
  std::vector<Reading> readings;
  std::vector<Symbol> chunks;
};

inline Symbol sentence_end_tag() {
  static const Symbol tag = intern("SENT_END");
  return tag;
}

inline Symbol paragraph_end_tag() {
  static const Symbol tag = intern("PARA_END");
  return tag;
}

inline bool has_tag(const Token& token, Symbol tag) { return std::ranges::contains(token.readings, tag, &Reading::tag); }

inline void add_reading(Token& token, Reading reading) {
  if (!token.readings.empty() && token.readings.back().tag == Symbol::none) token.readings.pop_back();
  token.readings.push_back(reading);
}

inline void add_end_tag(Token& token, Symbol tag) {
  if (!has_tag(token, tag)) add_reading(token, {token.readings.front().lemma, tag});
}

struct Sentence {
  std::string_view text;
  std::uint32_t offset = 0;
  std::vector<Token> tokens;
  std::vector<std::uint32_t> words;
  std::vector<Token> raw_tokens;
};

struct Document {
  std::string_view text;
  std::vector<Sentence> sentences;
};

struct Match {
  std::string rule;
  std::uint32_t from = 0;
  std::uint32_t to = 0;
  std::vector<std::string> suggestions;
  int priority = 0;
};
