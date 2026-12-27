#include "spelling_search.hpp"

#include <algorithm>
#include <cstdlib>
#include <sstream>
#include <unordered_set>

#include "folding.hpp"
#include "unicode.hpp"

namespace {

constexpr char separator = '+';
constexpr char first_frequency_code = 'A';
constexpr int frequency_ranges = 26;
constexpr int max_searches = 14;
constexpr int max_respelling_depth = 6;
constexpr int min_length_for_respelling_search = 4;

int continuation_bytes(char lead) {
  const auto byte = static_cast<unsigned char>(lead);
  return byte >= 0xF0 ? 3 : byte >= 0xE0 ? 2 : byte >= 0xC0 ? 1 : 0;
}

std::uint64_t letter_bit(char16_t letter) { return std::uint64_t{1} << letter % 64; }

bool matches_at(const std::u16string& word, int position, const std::u16string& part) {
  return word.compare(static_cast<std::size_t>(position), part.size(), part) == 0;
}

}  // namespace

int suggestion_weight(int distance, int frequency) { return distance * frequency_ranges + frequency_ranges - frequency - 1; }

void remove_repeated(std::vector<Suggestion>& suggestions, std::string_view word) {
  std::unordered_set<std::string> seen{std::string(word)};
  std::erase_if(suggestions, [&](const Suggestion& suggestion) { return !seen.insert(suggestion.text).second; });
}

class Lexicon::Flattener {
 public:
  Flattener(const Automaton& dictionary, Frequencies frequencies, Lexicon& lexicon)
      : dictionary_(dictionary), frequencies_(frequencies), lexicon_(lexicon) {}

  Node flatten(Automaton::Node node) {
    if (node == 0) return 0;
    if (const auto known = nodes_.find(node); known != nodes_.end()) return known->second;
    std::vector<Letter> letters;
    std::string bytes;
    collect_letters(node, bytes, 0, letters);
    if (letters.empty()) return nodes_[node] = 0;

    const Node first = static_cast<Node>(lexicon_.arcs_.size());
    nodes_[node] = first;
    for (const Letter& letter : letters) lexicon_.arcs_.push_back(letter.arc);
    lexicon_.arcs_.back().last = 1;
    for (std::size_t i = 0; i < letters.size(); ++i) {
      const Node target = flatten(letters[i].target);
      lexicon_.arcs_[first + i].target = target;
    }
    return first;
  }

 private:
  struct Letter {
    Arc arc;
    Automaton::Node target;
  };

  void collect_letters(Automaton::Node node, std::string& bytes, int missing, std::vector<Letter>& letters) const {
    for (Automaton::Arc arc = dictionary_.first_arc(node);; arc = dictionary_.next_arc(arc)) {
      if (!bytes.empty() || arc.label != separator) {
        const int remaining = bytes.empty() ? continuation_bytes(arc.label) : missing - 1;
        bytes += arc.label;
        if (remaining > 0) {
          collect_letters(arc.target, bytes, remaining, letters);
        } else if (const std::u16string units = to_utf16(bytes); units.size() == 1) {
          letters.push_back({letter_arc(units.front(), arc), arc.target});
        }
        bytes.pop_back();
      }
      if (arc.last) return;
    }
  }

  Arc letter_arc(char16_t letter, const Automaton::Arc& arc) const {
    Arc result{};
    result.letter = letter;
    result.folded = fold(letter);
    result.word = arc.final;
    if (const auto entries = dictionary_.find(arc.target, separator); entries && entries->target != 0) {
      result.word = 1;
      if (frequencies_ == Frequencies::included)
        result.frequency = static_cast<std::uint32_t>(frequency_code(entries->target) - first_frequency_code);
    }
    return result;
  }

  char frequency_code(Automaton::Node node) const {
    Automaton::Arc arc = dictionary_.first_arc(node);
    while (!arc.final) arc = dictionary_.first_arc(arc.target);
    return arc.label;
  }

  const Automaton& dictionary_;
  Frequencies frequencies_;
  Lexicon& lexicon_;
  std::unordered_map<Automaton::Node, Node> nodes_;
};

Lexicon Lexicon::from(const Automaton& dictionary, Frequencies frequencies) {
  Lexicon lexicon;
  lexicon.root_ = Flattener(dictionary, frequencies, lexicon).flatten(dictionary.root());
  return lexicon;
}

Lexicon Lexicon::from(std::vector<std::u16string> words) {
  std::ranges::sort(words);
  const auto duplicates = std::ranges::unique(words);
  words.erase(duplicates.begin(), duplicates.end());

  Lexicon lexicon;
  const auto build = [&](auto& self, std::size_t begin, std::size_t end, std::size_t depth) -> Node {
    if (words[begin].size() == depth) ++begin;
    if (begin == end) return 0;
    const Node first = static_cast<Node>(lexicon.arcs_.size());
    std::vector<std::size_t> starts;
    for (std::size_t i = begin; i < end; ++i) {
      const char16_t letter = words[i][depth];
      if (!starts.empty() && words[starts.back()][depth] == letter) continue;
      starts.push_back(i);
      lexicon.arcs_.push_back({letter, fold(letter), 0, 0, words[i].size() == depth + 1, 0});
    }
    lexicon.arcs_.back().last = 1;
    starts.push_back(end);
    for (std::size_t i = 0; i + 1 < starts.size(); ++i) {
      const Node target = self(self, starts[i], starts[i + 1], depth + 1);
      lexicon.arcs_[first + i].target = target;
    }
    return first;
  };
  lexicon.root_ = build(build, 0, words.size(), 0);
  return lexicon;
}

std::optional<int> Lexicon::frequency(std::string_view word) const {
  Node node = root_;
  const Arc* arc = nullptr;
  for (const char16_t letter : to_utf16(word)) {
    arc = first_arc(node);
    if (!arc) return std::nullopt;
    while (arc->letter != letter) {
      if (arc->last) return std::nullopt;
      ++arc;
    }
    node = arc->target;
  }
  if (!arc || !arc->word) return std::nullopt;
  return arc->frequency;
}

ReplacementPairs::ReplacementPairs(std::string_view description) {
  std::istringstream pairs{std::string(description)};
  for (std::string from, to; pairs >> from >> to;) {
    if (to.ends_with(',')) to.pop_back();
    const std::u16string source = to_utf16(from);
    const std::u16string target = to_utf16(to);
    if (target.size() <= 2) {
      auto& replacements = target.size() == 1 ? by_letter_ : by_letter_pair_;
      auto known = std::ranges::find(replacements, target, &Replacement::target);
      if (known == replacements.end()) known = replacements.insert(known, {target, {}});
      known->sources.push_back(source);
    } else {
      auto known = std::ranges::find(to_text_, source, [](const auto& pair) { return pair.first; });
      if (known == to_text_.end()) known = to_text_.insert(known, {source, {}});
      known->second.push_back(target);
    }
  }
}

std::vector<std::u16string> ReplacementPairs::respellings(const std::u16string& word) const {
  std::vector<std::u16string> words;
  collect_respellings(word, 0, 0, words);
  return words;
}

void ReplacementPairs::collect_respellings(const std::u16string& word, std::size_t from, int depth,
                                           std::vector<std::u16string>& words) const {
  const std::pair<std::u16string, std::vector<std::u16string>>* nearest = nullptr;
  std::size_t position = word.npos;
  if (depth <= max_respelling_depth) {
    for (const auto& pair : to_text_) {
      const std::size_t found = word.find(pair.first, from);
      if (found < position || (found == position && nearest && pair.first.size() >= nearest->first.size())) {
        position = found;
        nearest = &pair;
      }
    }
  }
  if (!nearest) {
    words.push_back(word);
    return;
  }

  const auto& [source, targets] = *nearest;
  collect_respellings(word, position + source.size(), depth + 1, words);
  for (const std::u16string& target : targets) {
    const std::size_t present = word.find(target, from + 1 > target.size() ? from + 1 - target.size() : 0);
    if (target.size() > source.size() && present != word.npos && (present == position || present + target.size() == position + 1)) continue;
    std::u16string respelled = word;
    respelled.replace(position, source.size(), target);
    collect_respellings(respelled, position + target.size(), depth + 1, words);
  }
}

SpellingSearch::SpellingSearch(const Lexicon& lexicon, const ReplacementPairs& replacements, int max_distance)
    : lexicon_(lexicon), replacements_(replacements), max_distance_(max_distance), allowed_distance_(max_distance) {
  const auto cell = [&](int row, int column) -> int& { return distances_[static_cast<std::size_t>(row * row_length + column)]; };
  const int last_row = 2 * max_distance + 2;
  for (int j = 0; j < row_length - max_distance - 1; ++j) cell(0, j) = cell(last_row, row_length - 1 - j) = max_distance + 1;
  for (int row = 0; row <= 2 * max_distance; ++row) cell(row, 0) = max_distance + 1 - row;
  for (int j = 0; j <= max_distance; ++j) cell(j + max_distance + 1, j) = j;
}

std::vector<Suggestion> SpellingSearch::similar_words(std::string_view word) {
  const std::u16string original = to_utf16(word);
  if (original.empty() || original.size() >= max_word_length) return {};
  found_.clear();

  std::vector<std::u16string> searched;
  if (original.size() == 1) {
    searched.push_back(original);
  } else {
    const auto add_known = [&](const std::string& text) {
      if (const auto frequency = lexicon_.frequency(text)) found_.push_back({text, suggestion_weight(0, *frequency)});
    };
    for (std::u16string& respelling : replacements_.respellings(original)) {
      const std::string text = to_utf8(respelling);
      if (lexicon_.contains(text)) {
        add_known(text);
      } else {
        const std::string lower = lowercase(text);
        add_known(lower);
        add_known(uppercase(text));
        add_known(uppercase_first(lower));
      }
      searched.push_back(std::move(respelling));
    }
  }

  if (searched.size() > max_searches) searched.resize(max_searches);
  for (std::size_t i = 0; i < searched.size(); ++i) {
    if (i > 0 && searched[i].size() < min_length_for_respelling_search) break;
    if (searched[i].size() >= max_word_length) continue;
    prepare(std::move(searched[i]));
    search(0, lexicon_.root(), 0, 0, any_letter);
  }

  std::ranges::stable_sort(found_, {}, &Suggestion::weight);
  remove_repeated(found_, word);
  return std::move(found_);
}

void SpellingSearch::prepare(std::u16string word) {
  word_ = std::move(word);
  word_length_ = static_cast<int>(word_.size());
  folded_word_ = word_;
  std::ranges::transform(folded_word_, folded_word_.begin(), fold);
  allowed_distance_ = word_length_ <= max_distance_ ? word_length_ - 1 : max_distance_;

  positions_.assign(static_cast<std::size_t>(word_length_ + max_distance_ + 1), {});
  for (int i = 0; i < static_cast<int>(positions_.size()); ++i) {
    Position& position = positions_[static_cast<std::size_t>(i)];
    for (int near = std::max(0, i - max_distance_ - 1); near <= std::min(word_length_ - 1, i + max_distance_); ++near)
      position.nearby_letters |= letter_bit(folded_word_[static_cast<std::size_t>(near)]);
    if (i < word_length_) {
      for (const auto& [target, sources] : replacements_.by_letter()) {
        const auto source = std::ranges::find_if(sources, [&](const std::u16string& text) { return matches_at(word_, i, text); });
        if (source != sources.end()) position.by_letter.push_back({target[0], static_cast<int>(source->size())});
      }
    }
    if (i == 0 || i > word_length_) continue;
    for (const auto& [target, sources] : replacements_.by_letter_pair()) {
      const bool already_written = matches_at(word_, i - 1, target);
      const auto source = std::ranges::find_if(
          sources, [&](const std::u16string& text) { return (already_written && text.size() == 2) || matches_at(word_, i - 1, text); });
      if (source != sources.end() && !(already_written && source->size() == 2))
        position.by_letter_pair.push_back({target[0], target[1], static_cast<int>(source->size())});
    }
  }
}

void SpellingSearch::search(int depth, Lexicon::Node node, int word_index, int candidate_index, LetterSet possible_letters) {
  const Lexicon::Arc* arc = lexicon_.first_arc(node);
  if (!arc || candidate_index >= max_word_length) return;
  const Position& position = positions_[static_cast<std::size_t>(word_index)];
  const bool replaceable = !position.by_letter.empty() || !position.by_letter_pair.empty();
  if (replaceable || word_index != depth) possible_letters = any_letter;
  std::optional<int> distance_of_distant_letter;
  for (;; ++arc) {
    if (possible_letters & letter_bit(arc->folded)) {
      candidate_[static_cast<std::size_t>(candidate_index)] = arc->letter;
      folded_candidate_[static_cast<std::size_t>(candidate_index)] = arc->folded;
      const bool ends = ends_candidate(*arc, word_index);

      if (const int length = replaced_by_letter_pair(position, candidate_index)) {
        if (ends) accept(*arc, candidate_index, distance_at(depth - 1, depth - 1) + std::abs(word_length_ + 1 - word_index - length));
        const int kept = distance_at(depth, depth);
        distance_at(depth, depth) = distance_at(depth - 1, depth - 1);
        search(depth, arc->target, word_index + length - 1, candidate_index + 1, any_letter);
        distance_at(depth, depth) = kept;
      }
      if (const int length = replaced_by_letter(position, candidate_index)) {
        if (ends) accept(*arc, candidate_index, distance_at(depth, depth) + std::abs(word_length_ - word_index - length));
        search(depth, arc->target, word_index + length, candidate_index + 1, any_letter);
      }

      const bool distant = !replaceable && !(position.nearby_letters & letter_bit(arc->folded));
      const int distance =
          distant && distance_of_distant_letter ? *distance_of_distant_letter : cut_off_distance(depth, word_index, candidate_index);
      distance_of_distant_letter = distant ? std::optional(distance) : std::nullopt;
      if (distance <= allowed_distance_) {
        if (ends)
          accept(*arc, candidate_index, edit_distance(word_length_ - 1 - (word_index - depth), depth, word_length_ - 1, candidate_index));
        const LetterSet next_letters =
            distance == max_distance_ ? letters_within_distance(depth + 1, word_index + 1, candidate_index + 1) : any_letter;
        if (next_letters) search(depth + 1, arc->target, word_index + 1, candidate_index + 1, next_letters);
      }
    }
    if (arc->last) return;
  }
}

SpellingSearch::LetterSet SpellingSearch::letters_within_distance(int depth, int word_index, int candidate_index) {
  const Position& position = positions_[static_cast<std::size_t>(word_index)];
  if (!position.by_letter.empty() || !position.by_letter_pair.empty()) return any_letter;
  const int highest = std::min(word_length_ - 1 - (word_index - depth), depth + allowed_distance_);
  LetterSet letters = 0;
  for (int i = std::max(0, depth - allowed_distance_); i <= highest; ++i) {
    const auto letter = static_cast<std::size_t>(word_index + i - depth);
    if (distance_at(i, depth) <= allowed_distance_) letters |= letter_bit(folded_word_[letter]);
    if (letter > 0 && word_[letter] == candidate_[static_cast<std::size_t>(candidate_index) - 1])
      letters |= letter_bit(folded_word_[letter - 1]);
  }
  return letters;
}

bool SpellingSearch::ends_candidate(const Lexicon::Arc& arc, int word_index) const {
  return arc.word && std::abs(word_length_ - 1 - word_index) <= allowed_distance_;
}

void SpellingSearch::accept(const Lexicon::Arc& arc, int candidate_index, int distance) {
  if (distance > allowed_distance_) return;
  const std::u16string_view text(candidate_.data(), static_cast<std::size_t>(candidate_index) + 1);
  found_.push_back({to_utf8(text), suggestion_weight(distance, static_cast<int>(arc.frequency))});
}

int SpellingSearch::edit_distance(int i, int j, int word_index, int candidate_index) {
  const auto letter = static_cast<std::size_t>(word_index);
  const auto other = static_cast<std::size_t>(candidate_index);
  int result;
  if (folded_word_[letter] == folded_candidate_[other]) {
    result = distance_at(i, j);
  } else if (word_index > 0 && candidate_index > 0 && word_[letter] == candidate_[other - 1] && word_[letter - 1] == candidate_[other]) {
    result = 1 + std::min({distance_at(i - 1, j - 1), distance_at(i + 1, j), distance_at(i, j + 1)});
  } else {
    result = 1 + std::min({distance_at(i, j), distance_at(i + 1, j), distance_at(i, j + 1)});
  }
  return distance_at(i + 1, j + 1) = result;
}

int SpellingSearch::cut_off_distance(int depth, int word_index, int candidate_index) {
  const int lowest = std::max(0, depth - allowed_distance_);
  const int highest = std::min(word_length_ - 1 - (word_index - depth), depth + allowed_distance_);
  int minimum = allowed_distance_ + 1;
  for (int i = lowest; i <= highest; ++i) minimum = std::min(minimum, edit_distance(i, depth, word_index + i - depth, candidate_index));
  return minimum;
}

int SpellingSearch::replaced_by_letter(const Position& position, int candidate_index) const {
  for (const auto& [letter, length] : position.by_letter) {
    if (letter == candidate_[static_cast<std::size_t>(candidate_index)]) return length;
  }
  return 0;
}

int SpellingSearch::replaced_by_letter_pair(const Position& position, int candidate_index) const {
  if (candidate_index == 0) return 0;
  for (const auto& [first, second, length] : position.by_letter_pair) {
    if (first == candidate_[static_cast<std::size_t>(candidate_index) - 1] &&
        second == candidate_[static_cast<std::size_t>(candidate_index)])
      return length;
  }
  return 0;
}
