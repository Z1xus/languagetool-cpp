#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <unordered_set>

#include "regex.hpp"

enum class IndefiniteArticle { unknown, a, an, a_or_an };

class IndefiniteArticles {
 public:
  explicit IndefiniteArticles(const std::filesystem::path& data);
  IndefiniteArticle article_for(std::string_view token, bool whitespace_before) const;

 private:
  std::unordered_set<std::string> words_after_a_;
  std::unordered_set<std::string> words_after_an_;
  Regex ignored_characters_{"[^αa-zA-Z0-9\\.;,:']"};
  Regex an_prefix_{"^(unidentif|uni[mn])[a-z]+$", Regex::Case::insensitive};
  Regex a_despite_vowel_{"^(eu|one|uni|u[rst][aeiou])[a-z]*$", Regex::Case::insensitive};
};
