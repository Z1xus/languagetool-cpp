#pragma once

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
