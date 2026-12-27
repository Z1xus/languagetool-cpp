#pragma once

#include <filesystem>
#include <memory>
#include <string_view>
#include <vector>

#include "dictionary.hpp"

class Segmenter {
 public:
  Segmenter(const std::filesystem::path& data, const Tagger& tagger);
  ~Segmenter();
  std::vector<std::string_view> sentences(std::string_view text) const;
  std::vector<std::string_view> tokens(std::string_view sentence) const;

 private:
  struct State;
  std::unique_ptr<State> state_;
};
