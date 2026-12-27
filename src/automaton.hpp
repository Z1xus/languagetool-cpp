#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class Automaton {
 public:
  using Node = std::uint32_t;

  struct Arc {
    Node node;
    Node target;
    char label;
    bool final;
    bool last;
  };

  explicit Automaton(const std::filesystem::path& path);

  Node root() const { return root_; }
  Arc first_arc(Node node) const;
  Arc next_arc(const Arc& arc) const;
  std::optional<Arc> find(Node node, char label) const;
  std::optional<Arc> walk(Node node, std::string_view text) const;
  void for_each_sequence(Node node, const std::function<void(std::string_view)>& consume) const;

 private:
  struct Decoded {
    Arc arc;
    std::uint32_t end;
    bool target_follows_node;
  };
  Decoded decode(std::uint32_t position) const;
  Arc arc_at(std::uint32_t position) const;
  void collect(Node node, std::string& sequence, const std::function<void(std::string_view)>& consume) const;

  std::vector<unsigned char> bytes_;
  std::string labels_;
  Node root_ = 0;
};

using WordEntry = std::function<void(std::string_view stem, std::string_view tag)>;
void for_each_entry(const Automaton& dictionary, std::string_view word, const WordEntry& consume);
