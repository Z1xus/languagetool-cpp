#pragma once

#include <filesystem>
#include <fstream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "analysis.hpp"

namespace rules {

template <typename Value>
class SymbolMemo {
 public:
  template <typename Compute>
  Value get(Symbol symbol, Compute compute) {
    const auto index = static_cast<std::size_t>(symbol);
    if (index < values_.size() && values_[index]) return *values_[index];
    const Value value = compute(view(symbol));
    if (index >= values_.size()) values_.resize(symbol_count());
    values_[index] = value;
    return value;
  }

 private:
  std::vector<std::optional<Value>> values_;
};

template <typename Consumer>
void for_each_entry(const std::filesystem::path& path, Consumer consume) {
  std::ifstream file(path);
  if (!file) throw std::runtime_error("cannot read " + path.string());
  for (std::string line; std::getline(file, line);) {
    if (!line.empty() && line.front() != '#') consume(std::string_view(line));
  }
}

inline const Token& word(const Sentence& sentence, std::size_t index) { return sentence.tokens[sentence.words[index]]; }
inline std::size_t word_count(const Sentence& sentence) { return sentence.words.size(); }

std::string_view trim(std::string_view text);
std::string replace_all(std::string_view text, std::string_view wrong, std::string_view right);
std::string_view without_comment(std::string_view line);
std::vector<std::string> split(std::string_view text, char separator);

bool is_single_character(std::string_view text);
bool is_letter(std::string_view character);
bool is_whitespace(std::string_view token);
bool contains_digit(std::string_view text);
bool is_all_uppercase(std::string_view text);
bool is_capitalized(std::string_view text);
bool is_mixed_case(std::string_view text);
bool is_camel_case(std::string_view text);
bool starts_with_uppercase(std::string_view text);
bool starts_with_lowercase(std::string_view text);

std::string uncapitalize(std::string_view text);
Symbol lowercased(Symbol text);
std::string replace_first_ignoring_case(std::string_view text, std::string_view needle, std::string_view replacement);
std::string specific_id(std::string_view rule, std::string_view text);

bool has_tag(const Token& token, Symbol tag);
bool has_tag_containing(const Token& token, std::string_view part);
bool preceded_by_whitespace(const Token& token);

}  // namespace rules
