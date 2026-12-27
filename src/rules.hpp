#pragma once

#include <filesystem>
#include <memory>
#include <vector>

#include "analysis.hpp"
#include "dictionary.hpp"

class CodedRules {
 public:
  CodedRules(const std::filesystem::path& data, const Speller& speller);
  ~CodedRules();
  void check(const Document& document, std::vector<Match>& matches) const;

 private:
  struct State;
  std::unique_ptr<State> state_;
};
