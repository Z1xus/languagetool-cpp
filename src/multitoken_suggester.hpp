#pragma once

#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

std::string spelling_form(std::string_view line);

class MultitokenSuggester {
 public:
  using Misspelled = std::function<bool(std::string_view)>;

  MultitokenSuggester(const std::filesystem::path& data, Misspelled misspelled);
  std::vector<std::string> suggest(std::string_view phrase, bool words_accepted) const;

 private:
  struct Entry {
    std::u16string key;
    std::vector<std::u16string> parts;
    std::vector<std::string> phrases;
  };
  struct Candidate {
    std::string text;
    int weight;
  };

  bool is_split_error(const std::string& phrase) const;
  void find_similar(const std::u16string& key, std::vector<Candidate>& candidates) const;

  Misspelled misspelled_;
  std::unordered_map<char16_t, std::vector<Entry>> entries_;
  std::unordered_map<std::u16string, std::vector<std::string>> phrases_without_spaces_;
};
