#pragma once

#include <filesystem>
#include <memory>
#include <vector>

#include "analysis.hpp"

class Chunker {
 public:
  explicit Chunker(const std::filesystem::path& data);
  ~Chunker();
  void add_chunks(std::vector<Token>& tokens) const;

 private:
  struct State;
  std::unique_ptr<State> state_;
};
