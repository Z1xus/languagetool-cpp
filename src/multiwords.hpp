#pragma once

#include <filesystem>
#include <memory>

#include "analysis.hpp"

class Multiwords {
 public:
  explicit Multiwords(const std::filesystem::path& data);
  ~Multiwords();
  void apply(Sentence& sentence) const;

 private:
  struct State;
  std::unique_ptr<State> state_;
};
