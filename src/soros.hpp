#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "regex.hpp"

class Soros {
 public:
  Soros(std::string source, std::string_view language);
  std::string spell(std::string_view number) const { return spell(number, true, true); }

 private:
  struct Rule {
    Regex pattern;
    std::string replacement;
    bool only_at_start;
    bool only_at_end;
  };
  std::string spell(std::string_view input, bool at_start, bool at_end) const;

  std::vector<Rule> rules_;
  Regex call_;
};
