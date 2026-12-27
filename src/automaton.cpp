#include "automaton.hpp"

#include <fstream>
#include <iterator>
#include <stdexcept>

namespace {

constexpr std::string_view cfsa2_header("\\fsa\xC6\x00\x07", 7);
constexpr unsigned char target_follows = 1 << 7;
constexpr unsigned char last_arc = 1 << 6;
constexpr unsigned char final_arc = 1 << 5;
constexpr unsigned char label_index = final_arc - 1;
constexpr char separator = '+';

}  // namespace

Automaton::Automaton(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  bytes_.assign(std::istreambuf_iterator<char>(file), {});
  const std::string_view content(reinterpret_cast<const char*>(bytes_.data()), bytes_.size());
  if (!content.starts_with(cfsa2_header)) throw std::runtime_error("not a supported CFSA2 dictionary: " + path.string());
  const std::size_t label_count = bytes_.at(cfsa2_header.size());
  labels_ = content.substr(cfsa2_header.size() + 1, label_count);
  bytes_.erase(bytes_.begin(), bytes_.begin() + static_cast<std::ptrdiff_t>(cfsa2_header.size() + 1 + label_count));
  root_ = arc_at(0).target;
}

Automaton::Decoded Automaton::decode(std::uint32_t position) const {
  Decoded decoded{};
  decoded.arc.node = position;
  const unsigned char flags = bytes_[position++];
  const unsigned char index = flags & label_index;
  decoded.arc.label = index == 0 ? static_cast<char>(bytes_[position++]) : labels_[index];
  decoded.arc.final = flags & final_arc;
  decoded.arc.last = flags & last_arc;
  decoded.target_follows_node = flags & target_follows;
  if (!decoded.target_follows_node) {
    int shift = 0;
    unsigned char group;
    do {
      group = bytes_[position++];
      decoded.arc.target |= static_cast<Node>(group & 0x7F) << shift;
      shift += 7;
    } while (group & 0x80);
  }
  decoded.end = position;
  return decoded;
}

Automaton::Arc Automaton::arc_at(std::uint32_t position) const {
  Decoded decoded = decode(position);
  if (decoded.target_follows_node) {
    Decoded last = decoded;
    while (!last.arc.last) last = decode(last.end);
    decoded.arc.target = last.end;
  }
  return decoded.arc;
}

Automaton::Arc Automaton::first_arc(Node node) const { return arc_at(node); }

Automaton::Arc Automaton::next_arc(const Arc& arc) const { return arc_at(decode(arc.node).end); }

std::optional<Automaton::Arc> Automaton::find(Node node, char label) const {
  if (node == 0) return std::nullopt;
  Decoded decoded = decode(node);
  while (decoded.arc.label != label) {
    if (decoded.arc.last) return std::nullopt;
    decoded = decode(decoded.end);
  }
  return arc_at(decoded.arc.node);
}

std::optional<Automaton::Arc> Automaton::walk(Node node, std::string_view text) const {
  std::optional<Arc> arc;
  for (const char label : text) {
    arc = find(node, label);
    if (!arc) return std::nullopt;
    node = arc->target;
  }
  return arc;
}

void Automaton::for_each_sequence(Node node, const std::function<void(std::string_view)>& consume) const {
  std::string sequence;
  collect(node, sequence, consume);
}

void Automaton::collect(Node node, std::string& sequence, const std::function<void(std::string_view)>& consume) const {
  if (node == 0) return;
  for (Arc arc = first_arc(node);; arc = next_arc(arc)) {
    sequence += arc.label;
    if (arc.final) consume(sequence);
    collect(arc.target, sequence, consume);
    sequence.pop_back();
    if (arc.last) return;
  }
}

void for_each_entry(const Automaton& dictionary, std::string_view word, const WordEntry& consume) {
  if (word.empty() || word.contains(separator)) return;
  const auto end = dictionary.walk(dictionary.root(), word);
  if (!end) return;
  const auto entries = dictionary.find(end->target, separator);
  if (!entries) return;
  dictionary.for_each_sequence(entries->target, [&](std::string_view encoded) {
    const std::size_t tag_separator = encoded.find(separator, 1);
    const auto removed = static_cast<unsigned char>(encoded.front() - 'A');
    const std::string_view kept = removed > word.size() ? std::string_view() : word.substr(0, word.size() - removed);
    const std::string stem = std::string(kept).append(encoded.substr(1, tag_separator == encoded.npos ? encoded.npos : tag_separator - 1));
    consume(stem, tag_separator == encoded.npos ? std::string_view() : encoded.substr(tag_separator + 1));
  });
}
