#include "pattern_index.hpp"

#include <algorithm>
#include <bit>
#include <limits>

namespace {

constexpr std::uint16_t unbounded = std::numeric_limits<std::uint16_t>::max();
constexpr std::size_t known_symbol_limit = 16384;
constexpr int regex_text_cost = 400;
constexpr int tag_cost = 4000;
constexpr int unusable = std::numeric_limits<int>::max();

int literal_cost(std::string_view text) {
  if (text.size() <= 3) return 100;
  if (text.size() == 4) return 30;
  return text.size() == 5 ? 10 : 3;
}

int anchor_cost(const PatternElement& element, const PatternTests& tests) {
  const auto& reading = element.reading;
  if (element.minimum == 0 || element.referenced) return unusable;
  if (reading.has_text && !reading.negated) {
    const auto literals = tests.words.literals(reading.text);
    if (literals.empty()) return regex_text_cost;
    int cost = 0;
    for (const auto& literal : literals) cost += literal_cost(view(static_cast<Symbol>(literal.value)));
    return std::min(cost, tag_cost - 1);
  }
  if (reading.has_tag && !reading.tag_negated) return element.sentence_start ? tag_cost / 8 : tag_cost;
  return unusable;
}

std::uint16_t bounded(int count) { return static_cast<std::uint16_t>(std::min<int>(count, unbounded - 1)); }

}  // namespace

PatternIndex::PatternIndex(const PatternTests& tests, std::span<const TokenPattern* const> patterns)
    : tests_(tests), pattern_count_(patterns.size()) {
  for (std::uint32_t pattern = 0; pattern < patterns.size(); ++pattern) {
    if (!patterns[pattern]) {
      unanchored_.push_back(pattern);
      continue;
    }
    const auto& elements = patterns[pattern]->elements;
    std::size_t best = elements.size();
    int best_cost = unusable;
    Posting posting{pattern, 0, 0, 0, {}};
    int least = 0;
    int most = 0;
    for (std::size_t i = 0; i < elements.size(); ++i) {
      const auto& element = elements[i];
      const int cost = anchor_cost(element, tests);
      if (cost < best_cost) {
        best = i;
        best_cost = cost;
        posting.least = bounded(least);
        posting.most = most == unlimited ? unbounded : bounded(most);
      }
      least += std::min(element.minimum, 1);
      if (most != unlimited)
        most = element.maximum == unlimited || element.skip == unlimited ? unlimited : most + element.maximum + element.skip;
    }
    if (best == elements.size()) {
      unanchored_.push_back(pattern);
      continue;
    }
    const auto& anchor = elements[best];
    const int before = best > 0 && elements[best - 1].skip == 0 ? anchor_cost(elements[best - 1], tests) : unusable;
    const int after =
        best + 1 < elements.size() && anchor.maximum == 1 && anchor.skip == 0 ? anchor_cost(elements[best + 1], tests) : unusable;
    if (std::min(before, after) != unusable) {
      posting.neighbor_step = before <= after ? -1 : 1;
      posting.neighbor = elements[best + posting.neighbor_step].reading;
    }
    const bool by_tag = !anchor.reading.has_text || anchor.reading.negated;
    auto& anchors = by_tag ? tags_ : anchor.reading.inflected ? lemmas_ : texts_;
    const auto& matching = by_tag ? tests.tags : tests.words;
    const SymbolTest test = by_tag ? anchor.reading.tag : anchor.reading.text;
    const auto literals = matching.literals(test);
    if (literals.empty()) anchors.tested.push_back({test, posting});
    for (const auto& literal : literals) {
      (literal.kind == SymbolTest::Kind::exact ? anchors.exact : anchors.folded)[literal.value].push_back(posting);
    }
  }
}

void PatternIndex::trim() {
  for (auto* anchors : {&texts_, &lemmas_, &tags_}) {
    if (anchors->known_count < known_symbol_limit) continue;
    anchors->known.clear();
    anchors->known_count = 0;
  }
}

const std::vector<PatternIndex::Posting>& PatternIndex::postings(Anchors& anchors, const SymbolTests& tests, const SymbolRow& row) {
  const auto index = static_cast<std::size_t>(row.symbol);
  if (index >= anchors.known.size()) anchors.known.resize(std::max<std::size_t>(index + 1, symbol_count()));
  auto& known = anchors.known[index];
  if (known) return *known;
  known = std::make_unique<std::vector<Posting>>();
  ++anchors.known_count;
  if (const auto found = anchors.exact.find(static_cast<std::uint32_t>(row.symbol)); found != anchors.exact.end())
    known->append_range(found->second);
  if (const auto found = anchors.folded.find(static_cast<std::uint32_t>(row.folded)); found != anchors.folded.end())
    known->append_range(found->second);
  for (const auto& [test, posting] : anchors.tested) {
    if (tests.matches(test, row)) known->push_back(posting);
  }
  return *known;
}

void PatternCandidates::collect(const SentenceView& sentence) {
  shift_ = std::max(0, static_cast<int>(std::bit_width(sentence.size())) - 6);
  std::ranges::fill(pending_, 0);
  for (const auto pattern : index_.unanchored_) {
    pending_[pattern / 64] |= std::uint64_t{1} << (pattern % 64);
    starts_[pattern] = ~std::uint64_t{0};
  }
  for (std::size_t position = 0; position < sentence.size(); ++position) add_word(sentence, position);
}

void PatternCandidates::add_word(const SentenceView& sentence, std::size_t position) {
  const auto& word = sentence[position];
  const auto& tests = index_.tests_;
  const auto add_all = [&](PatternIndex::Anchors& anchors, const SymbolTests& matching, const SymbolRow& row) {
    for (const auto& posting : PatternIndex::postings(anchors, matching, row)) add(sentence, posting, static_cast<int>(position));
  };
  add_all(index_.texts_, tests.words, *word.text);
  for (std::size_t i = 0; i < word.readings.size(); ++i) {
    const auto& reading = word.readings[i];
    const auto earlier = std::span(word.readings).first(i);
    if (std::ranges::find(earlier, reading.lemma, &ReadingView::lemma) == earlier.end())
      add_all(index_.lemmas_, tests.words, *reading.lemma);
    if (reading.tag) add_all(index_.tags_, tests.tags, *reading.tag);
  }
  if (!word.tagged) add_all(index_.tags_, tests.tags, sentence.unknown_tag());
}

void PatternCandidates::add(const SentenceView& sentence, const PatternIndex::Posting& posting, int position) {
  const int latest = position - posting.least;
  if (latest < 0 || (posting.neighbor_step != 0 && !sentence.matches(posting.neighbor, position + posting.neighbor_step))) return;
  const int earliest = posting.most == unbounded ? 0 : std::max(0, position - posting.most);
  const int low = earliest >> shift_;
  const int high = latest >> shift_;
  const std::uint64_t starts = (~std::uint64_t{0} >> (63 - (high - low))) << low;
  auto& word = pending_[posting.pattern / 64];
  const std::uint64_t bit = std::uint64_t{1} << (posting.pattern % 64);
  starts_[posting.pattern] = word & bit ? starts_[posting.pattern] | starts : starts;
  word |= bit;
}

int PatternCandidates::next_start(std::size_t pattern, int start, int limit) const {
  if (start >= limit) return limit;
  const std::uint64_t remaining = starts_[pattern] >> (start >> shift_);
  if (remaining == 0) return limit;
  const int skipped = std::countr_zero(remaining);
  return skipped == 0 ? start : std::min(limit, ((start >> shift_) + skipped) << shift_);
}

bool PatternCandidates::next(std::size_t& pattern) const {
  std::size_t index = pattern / 64;
  if (index >= pending_.size()) return false;
  std::uint64_t word = pending_[index] & (~std::uint64_t{0} << (pattern % 64));
  while (word == 0) {
    if (++index == pending_.size()) return false;
    word = pending_[index];
  }
  pattern = index * 64 + static_cast<std::size_t>(std::countr_zero(word));
  return true;
}
