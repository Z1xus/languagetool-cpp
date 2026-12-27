#include "pattern_matcher.hpp"

#include <algorithm>
#include <ranges>

bool PatternMatcher::reading_matches(const PatternElement& element, const WordView& word, const ReadingView& reading) const {
  if (element.referenced) {
    const auto resolved = std::ranges::find(resolved_, &element, &std::pair<const PatternElement*, SymbolTest>::first);
    if (resolved != resolved_.end()) return sentence_.matches(element.reading, resolved->second, word, reading);
  }
  return plain_matches(element.reading, word, reading);
}

bool PatternMatcher::hits_next_exception(const PatternElement& element, const WordView& word, const ReadingView& reading) const {
  return std::ranges::any_of(element.exceptions, [&](const ExceptionTest& exception) {
    return exception.next && plain_matches(exception.reading, word, reading);
  });
}

bool PatternMatcher::is_stopped(const PatternElement& element, const Gap& gap, int position) const {
  if (gap.width > 0) {
    if (!gap.previous || gap.previous->exceptions.empty()) return false;
    const auto& word = sentence_[position];
    return std::ranges::any_of(word.readings,
                               [&](const ReadingView& reading) { return hits_next_exception(*gap.previous, word, reading); });
  }
  if (element.exceptions.empty() || position + 1 >= static_cast<int>(sentence_.size())) return false;
  const auto& next = sentence_[position + 1];
  return hits_next_exception(element, next, next.readings[0]);
}

bool PatternMatcher::chunks_match(const PatternElement& element, const WordView& word) const {
  if (!element.chunk) return true;
  const auto& tests = sentence_.tests().chunks;
  return std::ranges::any_of(word.chunks, [&](const SymbolRow* chunk) { return tests.matches(*element.chunk, *chunk); }) !=
         element.reading.negated;
}

bool PatternMatcher::is_excepted(const PatternElement& element, int position) const {
  const auto& word = sentence_[position];
  const auto excepts = [&](const PatternElement& tested) {
    return std::ranges::any_of(tested.exceptions, [&](const ExceptionTest& exception) {
      return !exception.next && std::ranges::any_of(word.readings, [&](const ReadingView& reading) {
        return plain_matches(exception.reading, word, reading);
      });
    });
  };
  if (excepts(element) || std::ranges::any_of(element.all_of, excepts)) return true;
  if (position == 0) return false;
  const auto& previous = sentence_[position - 1];
  return std::ranges::any_of(element.previous_exceptions, [&](const ReadingTest& exception) {
    return std::ranges::any_of(previous.readings, [&](const ReadingView& reading) { return plain_matches(exception, previous, reading); });
  });
}

bool PatternMatcher::word_matches(const PatternElement& element, const Gap& gap, int position) {
  if (immunized_ && (*immunized_)[position]) return false;
  stopped_ = stopped_ || is_stopped(element, gap, position);
  if (stopped_) return false;
  const auto& word = sentence_[position];
  const auto has_reading = [&](const PatternElement& tested) {
    return std::ranges::any_of(word.readings, [&](const ReadingView& reading) { return reading_matches(tested, word, reading); });
  };
  return has_reading(element) && std::ranges::all_of(element.all_of, has_reading) && !is_excepted(element, position) &&
         chunks_match(element, word) &&
         std::ranges::all_of(element.all_of, [&](const PatternElement& member) { return chunks_match(member, word); });
}

bool PatternMatcher::later_element_matches(const TokenPattern& pattern, std::size_t index, int width, int position) {
  const Gap gap{&pattern.elements[index], width};
  for (auto next = index + 1; next < pattern.elements.size(); ++next) {
    if (word_matches(pattern.elements[next], gap, position)) return true;
    if (pattern.elements[next].minimum > 0) return false;
  }
  return false;
}

int PatternMatcher::count_repeats(const PatternElement& element, const Gap& gap, int position, int remaining) {
  int repeats = 0;
  const int end = static_cast<int>(sentence_.size()) - remaining;
  for (int count = 1; (element.maximum == unlimited || count < element.maximum) && position + count < end; ++count) {
    if (!word_matches(element, gap, position + count)) break;
    ++repeats;
  }
  return repeats;
}

void PatternMatcher::resolve(const PatternElement& element) {
  const auto& [reference, pattern, mode] = *element.referenced;
  const int position = match_.first + reference.token;
  if (position < 0 || position >= static_cast<int>(sentence_.size())) return;
  std::string joined;
  for (const auto& form : forms_.unchecked_forms(reference, sentence_.tokens(), position, 0)) {
    if (!joined.empty()) joined += '|';
    joined += form;
  }
  std::string text = pattern;
  const auto mark = "\\" + std::to_string(reference.token);
  text.replace(text.find(mark), mark.size(), joined);
  const bool sensitive = mode == Regex::Case::sensitive;
  const Symbol symbol = sensitive ? intern(text) : fold(intern(text));
  resolved_.push_back({&element, {sensitive ? SymbolTest::Kind::exact : SymbolTest::Kind::folded, static_cast<std::uint32_t>(symbol)}});
}

int PatternMatcher::start_limit(const TokenPattern& pattern) const {
  if (pattern.starts_sentence) return 1;
  const int words = static_cast<int>(sentence_.size());
  return std::min(words, std::max(0, words - static_cast<int>(pattern.elements.size()) + 1) + pattern.optional_count);
}

bool PatternMatcher::match_at(const TokenPattern& pattern, int start) {
  const int words = static_cast<int>(sentence_.size());
  const int size = static_cast<int>(pattern.elements.size());
  match_.first = match_.last = match_.first_marked = match_.last_marked = -1;
  match_.positions.clear();
  resolved_.clear();

  Gap gap;
  int shift = 0;
  for (int index = 0; index < size; ++index) {
    const auto& element = pattern.elements[index];
    if (element.referenced) resolve(element);
    const int expected = start + index + shift;
    stopped_ = false;
    if (gap.width + expected >= words || gap.width < 0) gap.width = words - (expected + 1);
    const int furthest = std::min({expected + gap.width, words - (size - index) + pattern.optional_count, words - 1});
    bool matched = false;
    for (int position = expected; position <= furthest && !matched; ++position) {
      const bool fits = word_matches(element, gap, position);
      if (element.minimum == 0 && later_element_matches(pattern, index, gap.width, position)) {
        matched = true;
        --shift;
        match_.positions.push_back(0);
      } else if (fits) {
        matched = true;
        const int repeats = count_repeats(element, gap, position, size - index - 1);
        match_.last = position + repeats;
        match_.positions.push_back(match_.last - expected + 1);
        shift += match_.last - expected;
        if (match_.first == -1) match_.first = position;
        if (element.inside_marker) {
          if (match_.first_marked == -1) match_.first_marked = position;
          match_.last_marked = match_.last;
        }
        gap.width = element.skip;
      }
    }
    if (!matched) return false;
    gap.previous = &element;
  }
  return match_.first != -1;
}

ActionRange action_range(const TokenPattern& pattern, const PatternMatch& match, std::size_t word_count) {
  const auto& positions = match.positions;
  const int size = static_cast<int>(positions.size());
  const auto skipped = [&](int position) { return position < size && positions[position] == 0; };
  int corrected = 0;
  int start_correction = pattern.start_correction;
  int end_correction = pattern.end_correction;
  if (start_correction > 0) {
    corrected = -1;
    for (const int position : positions | std::views::take(start_correction + 1)) corrected += position;
    for (int position = 0; position <= pattern.start_correction; ++position) start_correction -= skipped(position);
  }
  if (end_correction < 0) {
    for (int position = start_correction; position < size; ++position) end_correction += skipped(position);
  }
  const int matching = size - static_cast<int>(std::ranges::count(positions, 0));
  const int from = match.first + corrected;
  const int skipped_words = match.last_marked == -1 ? 0 : std::max(match.last_marked + 1 - from - matching, 0);
  const int count = matching + skipped_words - start_correction + end_correction;
  return {from, std::min(count, static_cast<int>(word_count) - from), start_correction, end_correction};
}
