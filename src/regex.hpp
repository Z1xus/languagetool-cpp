#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

struct pcre2_real_code_8;

class Regex {
 public:
  enum class Case { sensitive, insensitive };
  using Groups = std::vector<std::pair<std::size_t, std::size_t>>;
  static constexpr std::size_t unset = static_cast<std::size_t>(-1);

  explicit Regex(std::string_view java_pattern, Case mode = Case::sensitive);

  bool matches(std::string_view text) const;
  bool find(std::string_view text, std::size_t from = 0) const;
  bool find(std::string_view text, std::size_t from, Groups& groups) const;
  std::string replace_first(std::string_view text, std::string_view java_replacement) const;
  std::string replace_all(std::string_view text, std::string_view java_replacement) const;

 private:
  struct Free {
    void operator()(pcre2_real_code_8* code) const;
  };
  using Code = std::unique_ptr<pcre2_real_code_8, Free>;
  const pcre2_real_code_8* search_code() const;

  std::string pattern_;
  std::uint32_t options_;
  mutable Code search_;
  Code full_;
};
