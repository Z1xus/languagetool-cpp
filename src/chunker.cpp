#include "chunker.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <fstream>
#include <functional>
#include <limits>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

#include "folding.hpp"
#include "regex.hpp"
#include "unicode.hpp"

namespace {

constexpr std::size_t max_outcomes = 48;
constexpr std::size_t max_cached_words = 1 << 16;
constexpr std::size_t tagger_beam_width = 3;
constexpr std::size_t chunker_beam_width = 10;
constexpr std::uint8_t no_outcome = max_outcomes - 1;
constexpr std::uint32_t no_step = std::numeric_limits<std::uint32_t>::max();

struct Fragment {
  std::uint64_t hash = 0;
  std::uint64_t power = 1;

  friend constexpr Fragment operator+(Fragment left, Fragment right) {
    return {left.hash * right.power + right.hash, left.power * right.power};
  }
};

template <class Character>
constexpr Fragment fragment(std::basic_string_view<Character> text) {
  constexpr std::uint64_t base = 0x9E3779B97F4A7C15;
  Fragment result;
  for (const Character unit : text) result = result + Fragment{static_cast<std::uint64_t>(unit) + 1, base};
  return result;
}

consteval Fragment operator""_f(const char* text, std::size_t size) { return fragment(std::string_view(text, size)); }

using Sums = std::array<double, max_outcomes>;

struct Weights {
  std::uint32_t count = 0;
  std::uint32_t first = 0;
};

class Model {
 public:
  explicit Model(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    data_.resize((std::filesystem::file_size(path) + 7) / 8);
    if (!file.read(reinterpret_cast<char*>(data_.data()), static_cast<std::streamsize>(std::filesystem::file_size(path))))
      throw std::runtime_error("cannot read " + path.string());
    const std::uint64_t* position = data_.data();
    const auto [outcome_count, feature_slots, word_slots, weight_count] = *reinterpret_cast<const std::array<std::uint64_t, 4>*>(position);
    position += 4;
    for (std::size_t i = 0; i < outcome_count; ++i, position += 2) outcomes_.emplace_back(reinterpret_cast<const char*>(position));
    features_ = {reinterpret_cast<const Slot*>(position), feature_slots};
    position += 2 * feature_slots;
    words_ = {reinterpret_cast<const Slot*>(position), word_slots};
    position += 2 * word_slots;
    weights_ = reinterpret_cast<const double*>(position);
    weight_outcomes_ = reinterpret_cast<const std::uint8_t*>(position + weight_count);
  }

  const std::vector<std::string>& outcomes() const { return outcomes_; }

  Weights weights(Fragment feature) const {
    const std::uint64_t packed = lookup(features_, feature.hash).value_or(0);
    return {static_cast<std::uint32_t>(packed), static_cast<std::uint32_t>(packed >> 32)};
  }

  std::uint64_t allowed_outcomes(Fragment word) const { return lookup(words_, word.hash).value_or(~std::uint64_t{0}); }

  void add(Weights weights, Sums& sums) const {
    for (std::uint32_t i = weights.first; i < weights.first + weights.count; ++i) sums[weight_outcomes_[i]] += weights_[i];
  }

  void add(Fragment feature, Sums& sums) const { add(weights(feature), sums); }

 private:
  struct Slot {
    std::uint64_t hash;
    std::uint64_t value;
  };

  static std::optional<std::uint64_t> lookup(std::span<const Slot> slots, std::uint64_t hash) {
    constexpr std::uint64_t mixer = 0xD6E8FEB86659FD93;
    for (std::size_t i = hash * mixer >> (64 - std::countr_zero(slots.size()));; i = (i + 1) & (slots.size() - 1)) {
      if (slots[i].hash == 0) return std::nullopt;
      if (slots[i].hash == hash) return slots[i].value;
    }
  }

  std::vector<std::uint64_t> data_;
  std::vector<std::string> outcomes_;
  std::span<const Slot> features_;
  std::span<const Slot> words_;
  const double* weights_ = nullptr;
  const std::uint8_t* weight_outcomes_ = nullptr;
};

struct Sequence {
  double score = 0;
  std::uint32_t step = no_step;
  std::uint8_t last = no_outcome;
  std::uint8_t second_last = no_outcome;
};

class JavaPriorityQueue {
 public:
  bool empty() const { return items_.empty(); }
  std::size_t size() const { return items_.size(); }
  void clear() { items_.clear(); }

  void push(const Sequence& item) {
    std::size_t at = items_.size();
    items_.push_back(item);
    while (at > 0) {
      const std::size_t parent = (at - 1) / 2;
      if (item.score <= items_[parent].score) break;
      items_[at] = items_[parent];
      at = parent;
    }
    items_[at] = item;
  }

  Sequence pop() {
    const Sequence top = items_.front();
    const Sequence item = items_.back();
    items_.pop_back();
    if (items_.empty()) return top;
    std::size_t at = 0;
    while (at < items_.size() / 2) {
      std::size_t child = 2 * at + 1;
      if (child + 1 < items_.size() && items_[child + 1].score > items_[child].score) ++child;
      if (item.score >= items_[child].score) break;
      items_[at] = items_[child];
      at = child;
    }
    items_[at] = item;
    return top;
  }

 private:
  std::vector<Sequence> items_;
};

Sums log_probabilities(const Sums& sums, std::size_t outcome_count) {
  double total = 0;
  for (std::size_t i = 0; i < outcome_count; ++i) total += std::exp(sums[i]);
  const double log_total = std::log(total);
  Sums result;
  for (std::size_t i = 0; i < max_outcomes; ++i)
    result[i] = i < outcome_count ? sums[i] - log_total : -std::numeric_limits<double>::infinity();
  return result;
}

class BeamSearch {
 public:
  template <class Score, class Allowed>
  void run(std::size_t length, std::size_t outcome_count, std::size_t beam_width, Score score_at, Allowed allowed_at,
           std::vector<std::uint8_t>& best) {
    steps_.clear();
    current_.clear();
    current_.push({});
    for (std::size_t i = 0; i < length; ++i) {
      next_.clear();
      best_scores_.assign(beam_width, -std::numeric_limits<double>::infinity());
      for (std::size_t remaining = std::min(beam_width, current_.size()); remaining > 0; --remaining) {
        const Sequence sequence = current_.pop();
        if (sequence.score < best_scores_.back()) break;
        const Sums& scores = score_at(i, sequence);
        const std::uint64_t allowed = allowed_at(i, sequence) & ((std::uint64_t{1} << outcome_count) - 1);
        advance(sequence, scores, allowed, beam_width);
        if (next_.empty()) advance(sequence, scores, allowed, outcome_count);
      }
      std::swap(current_, next_);
    }
    best.resize(length);
    std::uint32_t step = current_.pop().step;
    for (std::size_t i = length; i-- > 0; step = steps_[step].previous) best[i] = steps_[step].outcome;
  }

 private:
  struct Step {
    std::uint32_t previous;
    std::uint8_t outcome;
  };

  void advance(const Sequence& sequence, const Sums& scores, std::uint64_t allowed, std::size_t max_rank) {
    const double floor = best_scores_.back();
    std::uint64_t candidates = 0;
    for (std::size_t i = 0; i < max_outcomes; ++i) candidates |= std::uint64_t{sequence.score + scores[i] >= floor} << i;
    for (candidates &= allowed; candidates != 0; candidates &= candidates - 1) {
      const auto outcome = static_cast<std::uint8_t>(std::countr_zero(candidates));
      const double score = sequence.score + scores[outcome];
      if (score < best_scores_.back()) continue;
      std::uint64_t rank = 0;
      for (const double other : scores) rank += other > scores[outcome];
      if (rank >= max_rank) continue;
      best_scores_.pop_back();
      best_scores_.insert(std::ranges::upper_bound(best_scores_, score, std::greater()), score);
      next_.push({score, static_cast<std::uint32_t>(steps_.size()), outcome, sequence.last});
      steps_.push_back({sequence.step, outcome});
    }
  }

  std::vector<Step> steps_;
  std::vector<double> best_scores_;
  JavaPriorityQueue current_;
  JavaPriorityQueue next_;
};

char32_t decode(std::string_view text, std::size_t& position) {
  const auto lead = static_cast<unsigned char>(text[position++]);
  if (lead < 0x80) return lead;
  const int trailing = lead >= 0xF0 ? 3 : lead >= 0xE0 ? 2 : 1;
  char32_t code_point = lead & (0x3F >> trailing);
  for (int i = 0; i < trailing && position < text.size(); ++i)
    code_point = code_point << 6 | (static_cast<unsigned char>(text[position++]) & 0x3F);
  return code_point;
}

bool is_space_separator(char32_t c) {
  return c == ' ' || c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F ||
         c == 0x3000;
}

bool is_whitespace(char32_t c) { return (c >= '\t' && c <= '\r') || (c >= 0x1C && c <= 0x1F) || is_space_separator(c); }

bool is_ignored_by_chunker(std::string_view token) {
  if (std::ranges::all_of(token, [](char byte) { return static_cast<unsigned char>(byte) <= ' '; })) return true;
  std::size_t position = 0;
  return is_space_separator(decode(token, position)) && position == token.size();
}

bool is_ascii_upper(char16_t c) { return c >= 'A' && c <= 'Z'; }
bool is_ascii_digit(char16_t c) { return c >= '0' && c <= '9'; }
bool is_ascii_alphanumeric(char16_t c) { return is_ascii_upper(c) || (c >= 'a' && c <= 'z') || is_ascii_digit(c); }

struct Word {
  std::size_t length;
  Fragment text;
  std::uint64_t allowed_tags;
  Sums tag_sums;
  Weights before;
  Weights second_before;
  Weights after;
  Weights second_after;
};

struct StringHash {
  using is_transparent = void;
  std::size_t operator()(std::string_view text) const { return std::hash<std::string_view>()(text); }
};

}  // namespace

struct Chunker::State {
  explicit State(const std::filesystem::path& data)
      : splitter(data / "resource/en/en-token.model"),
        tagger(data / "resource/en/en-pos-maxent.model"),
        chunker(data / "resource/en/en-chunker.model") {
    for (const std::string& name : tagger.outcomes()) tag_names.push_back(fragment(std::string_view(name)));
    for (const Fragment last : tag_names) {
      last_tag.push_back(tagger.weights("t="_f + last));
      for (const Fragment second_last : tag_names) last_two_tags.push_back(tagger.weights("t2="_f + second_last + ","_f + last));
    }
    const auto& names = chunker.outcomes();
    for (const std::string& name : names) {
      chunk_names.push_back(fragment(std::string_view(name)));
      chunk_symbols.push_back(intern(name));
    }
    chunks_allowed_after.fill(0);
    for (std::size_t outcome = 0; outcome < names.size(); ++outcome) {
      const bool inside = names[outcome].starts_with("I-");
      if (!inside) chunks_allowed_after[no_outcome] |= std::uint64_t{1} << outcome;
      for (std::size_t last = 0; last < names.size(); ++last) {
        if (!inside || (names[last] != "O" && names[last].substr(2) == names[outcome].substr(2)))
          chunks_allowed_after[last] |= std::uint64_t{1} << outcome;
      }
    }
    begin_noun_phrase = static_cast<std::uint8_t>(std::ranges::find(names, "B-NP") - names.begin());
    in_noun_phrase = static_cast<std::uint8_t>(std::ranges::find(names, "I-NP") - names.begin());
  }

  std::uint32_t add_word(std::u16string_view text) {
    const auto [entry, added] = word_ids.try_emplace(std::u16string(text), static_cast<std::uint32_t>(words.size()));
    if (!added) return entry->second;
    const Fragment whole = fragment(text);
    Word& word = words.emplace_back(Word{.length = text.size(),
                                         .text = whole,
                                         .allowed_tags = tagger.allowed_outcomes(whole),
                                         .tag_sums = {},
                                         .before = tagger.weights("p="_f + whole),
                                         .second_before = tagger.weights("pp="_f + whole),
                                         .after = tagger.weights("n="_f + whole),
                                         .second_after = tagger.weights("nn="_f + whole)});
    tagger.add("default"_f, word.tag_sums);
    tagger.add("w="_f + whole, word.tag_sums);
    for (std::size_t length = 1; length <= 4; ++length) {
      tagger.add("suf="_f + fragment(text.substr(text.size() - std::min(length, text.size()))), word.tag_sums);
      tagger.add("pre="_f + fragment(text.substr(0, length)), word.tag_sums);
    }
    if (text.contains(u'-')) tagger.add("h"_f, word.tag_sums);
    if (std::ranges::any_of(text, is_ascii_upper)) tagger.add("c"_f, word.tag_sums);
    if (std::ranges::any_of(text, is_ascii_digit)) tagger.add("d"_f, word.tag_sums);
    return entry->second;
  }

  void add_character_features(Fragment key, char16_t c, Sums& sums) const {
    splitter.add(key + "="_f + fragment(std::u16string_view(&c, 1)), sums);
    const std::u16string_view brackets = u"[{()}]";
    if (is_letter(c)) {
      splitter.add(key + "_alpha"_f, sums);
      if (is_upper(c)) splitter.add(key + "_caps"_f, sums);
    } else if (is_digit(c)) {
      splitter.add(key + "_num"_f, sums);
    } else if (c == '.' || c == '?' || c == '!') {
      splitter.add(key + "_eos"_f, sums);
    } else if (c == '`' || c == '"' || c == '\'') {
      splitter.add(key + "_quote"_f, sums);
    } else if (const std::size_t bracket = brackets.find(c); bracket != std::u16string_view::npos) {
      splitter.add(key + (bracket < 3 ? "_lp"_f : "_rp"_f), sums);
    }
  }

  bool in_category(char16_t c, const Regex& category) const {
    if (c >= 0xD800 && c <= 0xDFFF) return false;
    const char encoded[] = {static_cast<char>(0xE0 | c >> 12), static_cast<char>(0x80 | (c >> 6 & 0x3F)),
                            static_cast<char>(0x80 | (c & 0x3F))};
    if (c >= 0x800) return category.matches({encoded, 3});
    const char short_encoded[] = {static_cast<char>(0xC0 | c >> 6), encoded[2]};
    return category.matches({short_encoded, 2});
  }

  bool is_letter(char16_t c) const { return c < 0x80 ? is_ascii_alphanumeric(c) && !is_ascii_digit(c) : in_category(c, letter); }
  bool is_upper(char16_t c) const { return c < 0x80 ? is_ascii_upper(c) : in_category(c, upper); }
  bool is_digit(char16_t c) const { return c < 0x80 ? is_ascii_digit(c) : in_category(c, digit); }

  bool splits_at(std::u16string_view text, std::size_t index, Fragment prefix, Fragment suffix) const {
    const auto characters = [&](std::size_t first) { return fragment(text.substr(first, 2)); };
    Sums sums{};
    splitter.add("p="_f + prefix, sums);
    splitter.add("s="_f + suffix, sums);
    add_character_features("p1"_f, text[index - 1], sums);
    if (index > 1) {
      add_character_features("p2"_f, text[index - 2], sums);
      splitter.add("p21="_f + characters(index - 2), sums);
    } else {
      splitter.add("p2=bok"_f, sums);
    }
    splitter.add("p1f1="_f + characters(index - 1), sums);
    add_character_features("f1"_f, text[index], sums);
    if (index + 1 < text.size()) {
      add_character_features("f2"_f, text[index + 1], sums);
      splitter.add("f12="_f + characters(index), sums);
    } else {
      splitter.add("f2=bok"_f, sums);
    }
    if (text.front() == '&' && text.back() == ';') splitter.add("cc"_f, sums);
    return sums[0] >= sums[1];
  }

  void add_split(std::u16string_view text, std::vector<std::uint32_t>& out) {
    constexpr char16_t byte_order_mark = 0xFEFF;
    if (!text.contains(byte_order_mark)) {
      out.push_back(add_word(text));
      return;
    }
    const std::size_t last = text.find_last_not_of(byte_order_mark);
    if (last == std::u16string_view::npos) return;
    for (std::size_t start = 0; start <= last;) {
      const std::size_t end = text.find(byte_order_mark, start);
      out.push_back(add_word(end == start ? std::u16string_view() : text));
      if (end == std::u16string_view::npos) break;
      start = end + 1;
    }
  }

  const std::vector<std::uint32_t>& split(std::string_view chunk) {
    if (const auto found = splits.find(chunk); found != splits.end()) return found->second;
    std::vector<std::uint32_t>& out = splits.try_emplace(std::string(chunk)).first->second;
    const std::u16string text = to_utf16(chunk);
    const std::u16string_view whole = text;
    std::size_t start = 0;
    if (!std::ranges::all_of(text, is_ascii_alphanumeric)) {
      std::vector<Fragment> suffixes(text.size() + 1);
      for (std::size_t i = text.size(); i-- > 0;) suffixes[i] = fragment(whole.substr(i, 1)) + suffixes[i + 1];
      Fragment prefix;
      for (std::size_t i = 1; i < text.size(); ++i) {
        prefix = prefix + fragment(whole.substr(i - 1, 1));
        if (!splits_at(whole, i, prefix, suffixes[i])) continue;
        add_split(whole.substr(start, i - start), out);
        start = i;
      }
    }
    add_split(whole.substr(start), out);
    return out;
  }

  void read_words(const std::vector<Token>& tokens) {
    if (words.size() > max_cached_words) {
      words.clear();
      word_ids.clear();
      splits.clear();
    }
    text.clear();
    for (const Token& token : tokens) text += view(token.text);
    sentence.clear();
    chunk.clear();
    const auto finish_chunk = [&] {
      if (chunk.empty()) return;
      sentence.append_range(split(chunk));
      chunk.clear();
    };
    for (std::size_t position = 0; position < text.size();) {
      const std::size_t start = position;
      const char32_t c = decode(text, position);
      if (is_whitespace(c)) {
        finish_chunk();
      } else if (c == U'’') {
        chunk += '\'';
      } else {
        chunk.append(text, start, position - start);
      }
    }
    finish_chunk();
  }

  const Word& word(std::size_t index) const { return words[sentence[index]]; }

  void tag_words() {
    constexpr Fragment sentence_begin = "*SB*"_f;
    constexpr Fragment sentence_end = "*SE*"_f;
    const std::size_t length = sentence.size();
    const std::size_t tag_count = tag_names.size();
    struct Cached {
      std::uint64_t key;
      Sums scores;
    };
    std::array<Cached, tagger_beam_width> cache;
    std::size_t cached = 0;
    std::size_t cached_index = length;
    Sums shared;
    const auto score_at = [&](std::size_t i, const Sequence& sequence) -> const Sums& {
      if (cached_index != i) {
        cached_index = i;
        cached = 0;
        shared = word(i).tag_sums;
        tagger.add(i >= 1 ? word(i - 1).before : tagger.weights("p="_f + sentence_begin), shared);
        if (i >= 1) tagger.add(i >= 2 ? word(i - 2).second_before : tagger.weights("pp="_f + sentence_begin), shared);
        tagger.add(i + 1 < length ? word(i + 1).after : tagger.weights("n="_f + sentence_end), shared);
        if (i + 1 < length) tagger.add(i + 2 < length ? word(i + 2).second_after : tagger.weights("nn="_f + sentence_end), shared);
      }
      Fragment tags;
      if (i >= 1) tags = tags + tag_names[sequence.last];
      if (i >= 2) tags = tags + tag_names[sequence.second_last];
      for (std::size_t c = 0; c < cached; ++c) {
        if (cache[c].key == tags.hash) return cache[c].scores;
      }
      Sums sums = shared;
      if (i >= 1) tagger.add(last_tag[sequence.last], sums);
      if (i >= 2) tagger.add(last_two_tags[sequence.last * tag_count + sequence.second_last], sums);
      cache[cached] = {tags.hash, log_probabilities(sums, tag_count)};
      return cache[cached++].scores;
    };
    const auto allowed_at = [&](std::size_t i, const Sequence&) { return word(i).allowed_tags; };
    beam_search.run(length, tag_count, tagger_beam_width, score_at, allowed_at, tags);
  }

  struct ChunkContext {
    Fragment w_2, w_1, w0, w1, w2;
    Fragment t_2, t_1, t0, t1, t2;
  };

  ChunkContext chunk_context(std::size_t i) const {
    const std::size_t length = sentence.size();
    return {
        .w_2 = "w_2="_f + (i >= 2 ? word(i - 2).text : "bos"_f),
        .w_1 = "w_1="_f + (i >= 1 ? word(i - 1).text : "bos"_f),
        .w0 = "w0="_f + word(i).text,
        .w1 = "w1="_f + (i + 1 < length ? word(i + 1).text : "eos"_f),
        .w2 = "w2="_f + (i + 2 < length ? word(i + 2).text : "eos"_f),
        .t_2 = "t_2="_f + (i >= 2 ? tag_names[tags[i - 2]] : "bos"_f),
        .t_1 = "t_1="_f + (i >= 1 ? tag_names[tags[i - 1]] : "bos"_f),
        .t0 = "t0="_f + tag_names[tags[i]],
        .t1 = "t1="_f + (i + 1 < length ? tag_names[tags[i + 1]] : "eos"_f),
        .t2 = "t2="_f + (i + 2 < length ? tag_names[tags[i + 2]] : "eos"_f),
    };
  }

  void chunk_words() {
    const std::size_t length = sentence.size();
    const std::size_t chunk_count = chunk_names.size();
    struct Cached {
      std::uint8_t last;
      std::uint8_t second_last;
      Sums scores;
    };
    std::array<Cached, chunker_beam_width> cache;
    std::size_t cached = 0;
    std::size_t cached_index = length;
    std::array<Sums, max_outcomes> sums_by_last;
    std::uint64_t known_last = 0;
    std::array<Fragment, 19> features;
    Sums shared;
    const auto score_at = [&](std::size_t i, const Sequence& sequence) -> const Sums& {
      if (cached_index != i) {
        cached_index = i;
        cached = 0;
        known_last = 0;
        const auto [w_2, w_1, w0, w1, w2, t_2, t_1, t0, t1, t2] = chunk_context(i);
        features = {w_2, w_1, w0,        w1,       w2,      w_1 + w0, w0 + w1,        t_2,           t_1,         t0,
                    t1,  t2,  t_2 + t_1, t_1 + t0, t0 + t1, t1 + t2,  t_2 + t_1 + t0, t_1 + t0 + t1, t0 + t1 + t2};
        shared = {};
        for (const Fragment feature : features) chunker.add(feature, shared);
      }
      for (std::size_t c = 0; c < cached; ++c) {
        if (cache[c].last == sequence.last && cache[c].second_last == sequence.second_last) return cache[c].scores;
      }
      const Fragment p_1 = "p_1="_f + (i >= 1 ? chunk_names[sequence.last] : "bos"_f);
      const Fragment p_2 = i >= 2 ? "p_2"_f + chunk_names[sequence.second_last] : "p_2=bos"_f;
      Sums& by_last = sums_by_last[sequence.last];
      if (!(known_last >> sequence.last & 1)) {
        known_last |= std::uint64_t{1} << sequence.last;
        by_last = shared;
        chunker.add(p_1, by_last);
        for (const Fragment feature : features) chunker.add(p_1 + feature, by_last);
      }
      Sums sums = by_last;
      chunker.add(p_2, sums);
      chunker.add(p_2 + p_1, sums);
      cache[cached] = {sequence.last, sequence.second_last, log_probabilities(sums, chunk_count)};
      return cache[cached++].scores;
    };
    const auto allowed_at = [&](std::size_t, const Sequence& sequence) { return chunks_allowed_after[sequence.last]; };
    beam_search.run(length, chunk_count, chunker_beam_width, score_at, allowed_at, chunks);
  }

  void match_tokens(std::vector<Token>& tokens) {
    matched_tokens.assign(sentence.size(), nullptr);
    std::size_t next = 0;
    std::size_t token_start = 0;
    std::size_t word_start = 0;
    for (std::size_t i = 0; i < sentence.size(); word_start += word(i).length, ++i) {
      for (; next < tokens.size() && token_start <= word_start; ++next) {
        const std::string_view token = view(tokens[next].text);
        if (is_ignored_by_chunker(token)) continue;
        const std::size_t length = utf16_length(token);
        if (token_start == word_start) {
          if (length == word(i).length) matched_tokens[i] = &tokens[next];
          break;
        }
        token_start += length;
      }
    }
  }

  void write_chunks() {
    const std::size_t length = sentence.size();
    const auto in_phrase = [&](std::size_t i) { return chunks[i] == begin_noun_phrase || chunks[i] == in_noun_phrase; };
    const auto ends_phrase = [&](std::size_t i) { return i + 1 >= length || chunks[i + 1] != in_noun_phrase; };
    plural_from.assign(length + 1, false);
    for (std::size_t i = length; i-- > 0;) {
      const auto is_plural = [&](const Reading& reading) { return reading.tag == plural_noun; };
      plural_from[i] =
          in_phrase(i) && (plural_from[i + 1] || (matched_tokens[i] && std::ranges::any_of(matched_tokens[i]->readings, is_plural)));
    }
    const PhraseSymbols* phrase = nullptr;
    for (std::size_t i = 0; i < length; ++i) {
      std::vector<Symbol> symbols;
      if (chunks[i] == begin_noun_phrase) {
        std::size_t end = i;
        while (!ends_phrase(end)) ++end;
        phrase = plural_from[i] && plural_from[end] ? &plural : &singular;
        symbols.push_back(phrase->begin);
      }
      if (phrase && ends_phrase(i)) {
        symbols.push_back(phrase->end);
        phrase = nullptr;
      }
      if (phrase && chunks[i] == in_noun_phrase) symbols.push_back(phrase->inside);
      if (symbols.empty()) symbols.push_back(chunk_symbols[chunks[i]]);
      if (matched_tokens[i]) matched_tokens[i]->chunks = std::move(symbols);
    }
  }

  struct PhraseSymbols {
    Symbol begin;
    Symbol inside;
    Symbol end;
  };

  Model splitter;
  Model tagger;
  Model chunker;
  Regex letter{"\\p{L}"};
  Regex upper{"\\p{Lu}"};
  Regex digit{"\\p{Nd}"};
  std::vector<Fragment> tag_names;
  std::vector<Weights> last_tag;
  std::vector<Weights> last_two_tags;
  std::vector<Fragment> chunk_names;
  std::vector<Symbol> chunk_symbols;
  std::array<std::uint64_t, max_outcomes> chunks_allowed_after;
  std::uint8_t begin_noun_phrase;
  std::uint8_t in_noun_phrase;
  Symbol plural_noun = intern("NNS");
  PhraseSymbols singular{intern("B-NP-singular"), intern("I-NP-singular"), intern("E-NP-singular")};
  PhraseSymbols plural{intern("B-NP-plural"), intern("I-NP-plural"), intern("E-NP-plural")};

  std::unordered_map<std::u16string, std::uint32_t> word_ids;
  std::vector<Word> words;
  std::unordered_map<std::string, std::vector<std::uint32_t>, StringHash, std::equal_to<>> splits;

  std::string text;
  std::string chunk;
  std::vector<std::uint32_t> sentence;
  std::vector<std::uint8_t> tags;
  std::vector<std::uint8_t> chunks;
  std::vector<Token*> matched_tokens;
  std::vector<bool> plural_from;
  BeamSearch beam_search;
};

Chunker::Chunker(const std::filesystem::path& data) : state_(std::make_unique<State>(data)) {}

Chunker::~Chunker() = default;

void Chunker::add_chunks(std::vector<Token>& tokens) const {
  state_->read_words(tokens);
  state_->tag_words();
  state_->chunk_words();
  state_->match_tokens(tokens);
  state_->write_chunks();
}
