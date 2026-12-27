#include "pattern_disambiguation.hpp"

#include <algorithm>
#include <map>
#include <ranges>

#include "filters.hpp"
#include "multiwords.hpp"
#include "pattern_index.hpp"
#include "pattern_loader.hpp"
#include "pattern_matcher.hpp"
#include "pattern_readings.hpp"

namespace {

using Action = DisambiguationRule::Action;

struct AgreeingReadings {
  int first_word = 0;
  std::vector<Reading> first;
  std::vector<Reading> second;
};

const TagChoice& element_choice(const DisambiguationRule& rule, const PatternMatch& match, const ActionRange& range, int index) {
  const int end = static_cast<int>(rule.element_choices.size()) - 1;
  int element = std::clamp(index + range.first_element, 0, end);
  while (match.positions[element] == 0 && element < end + range.end_correction) ++element;
  return rule.element_choices[element];
}

}  // namespace

struct Disambiguator::State {
  State(const std::filesystem::path& data, const Tagger& tagger, const Synthesizer& synthesizer, const Speller& speller)
      : multiwords(data),
        filters(data, tagger, speller),
        loaded(load_disambiguation(data, tests)),
        index(tests, loaded.rules | std::views::transform([](const DisambiguationRule& rule) { return &rule.pattern; }) |
                         std::ranges::to<std::vector>()),
        candidates(index),
        forms(tagger, synthesizer),
        view(tests),
        matcher(view, forms),
        antipattern_matcher(view, forms) {}

  void apply_rules(Sentence& target);
  void apply_rule(const DisambiguationRule& rule, std::size_t number);
  void act(const DisambiguationRule& rule, const std::optional<AgreeingReadings>& agreeing);
  bool is_kept_by_filter(const DisambiguationRule& rule);
  bool hits_antipattern(const DisambiguationRule& rule);
  std::optional<AgreeingReadings> agree(const TokenPattern& pattern) const;

  Token& word(int position) const { return sentence->tokens[sentence->words[position]]; }
  Token& current(int position);
  void changed(int position);
  template <typename Change>
  void change_in_place(int position, Change change);
  template <typename Change>
  void change_later(int position, Change change);

  Multiwords multiwords;
  RuleFilters filters;
  PatternTests tests;
  DisambiguationRules loaded;
  PatternIndex index;
  PatternCandidates candidates;
  TokenForms forms;
  SentenceView view;
  PatternMatcher matcher;
  PatternMatcher antipattern_matcher;
  Sentence* sentence = nullptr;
  std::vector<bool> replaced;
  std::map<int, Token> pending;
};

Token& Disambiguator::State::current(int position) {
  const auto found = pending.find(position);
  return found == pending.end() ? word(position) : found->second;
}

void Disambiguator::State::changed(int position) {
  view.refresh(position);
  const int last = std::min(position + 1, static_cast<int>(view.size()) - 1);
  for (int affected = std::max(position - 1, 0); affected <= last; ++affected) candidates.add_word(view, affected);
}

template <typename Change>
void Disambiguator::State::change_in_place(int position, Change change) {
  if (const auto found = pending.find(position); found != pending.end()) {
    change(found->second);
    return;
  }
  change(word(position));
  if (!replaced[position]) change(sentence->raw_tokens[sentence->words[position]]);
  changed(position);
}

template <typename Change>
void Disambiguator::State::change_later(int position, Change change) {
  change(pending.try_emplace(position, word(position)).first->second);
}

std::optional<AgreeingReadings> Disambiguator::State::agree(const TokenPattern& pattern) const {
  const auto& elements = pattern.elements;
  const auto& match = matcher.match();
  const auto first = std::ranges::find(elements, true, &PatternElement::unified) - elements.begin();
  int position = match.first - 1;
  for (const int step : match.positions | std::views::take(first + 1)) position += step;
  const auto features = [&](const ReadingView& reading) {
    unsigned mask = 0;
    for (std::size_t i = 0; i < loaded.agreement_tests.size(); ++i) {
      if (reading.tag && tests.tags.matches(loaded.agreement_tests[i], *reading.tag)) mask |= 1u << i;
    }
    return mask;
  };
  const auto& left = view[position];
  const auto& right = view[position + match.positions[first + 1]];
  unsigned available = 0;
  for (const auto& reading : left.readings) {
    if (matcher.reading_matches(elements[first], left, reading)) available |= features(reading);
  }
  AgreeingReadings agreeing{position, {}, {}};
  unsigned shared = 0;
  for (std::size_t i = 0; i < right.readings.size(); ++i) {
    const unsigned common = available & features(right.readings[i]);
    if (common == 0 || !matcher.reading_matches(elements[first + 1], right, right.readings[i])) continue;
    shared |= common;
    agreeing.second.push_back(right.token->readings[i]);
  }
  if (shared == 0) return std::nullopt;
  for (std::size_t i = 0; i < left.readings.size(); ++i) {
    if ((features(left.readings[i]) & shared) != 0 && matcher.reading_matches(elements[first], left, left.readings[i]))
      agreeing.first.push_back(left.token->readings[i]);
  }
  return agreeing;
}

bool Disambiguator::State::is_kept_by_filter(const DisambiguationRule& rule) {
  if (!rule.filter) return true;
  const auto& match = matcher.match();
  const auto words = view.tokens().subspan(match.first, match.last - match.first + 1);
  const Match whole{rule.full_id, sentence->offset + words.front()->start, sentence->offset + words.back()->end, {}, 0};
  return filters
      .apply(rule.filter->java_class, whole,
             {*sentence, static_cast<std::uint32_t>(match.first), words, match.positions, rule.filter->arguments})
      .has_value();
}

bool Disambiguator::State::hits_antipattern(const DisambiguationRule& rule) {
  const auto words = view.tokens();
  const auto from = words[matcher.match().first]->start;
  const auto to = words[matcher.match().last]->end;
  for (const auto& antipattern : rule.antipatterns) {
    const int limit = std::min(antipattern_matcher.start_limit(*antipattern), matcher.match().last + 2);
    const int earliest = antipattern->longest == unlimited ? 0 : std::max(0, matcher.match().first - antipattern->longest);
    for (int start = earliest; start < limit; ++start) {
      if (!antipattern_matcher.match_at(*antipattern, start)) continue;
      const auto& found = antipattern_matcher.match();
      const auto found_from = words[found.first_marked == -1 ? found.first : found.first_marked]->start;
      const auto found_to = words[found.last_marked == -1 ? found.last : found.last_marked]->end;
      if (found_from < found_to && found_from <= to && found_to >= from) return true;
    }
  }
  return false;
}

void Disambiguator::State::act(const DisambiguationRule& rule, const std::optional<AgreeingReadings>& agreeing) {
  const auto range = action_range(rule.pattern, matcher.match(), view.size());
  const bool fits = !rule.new_readings.empty() && static_cast<int>(rule.new_readings.size()) == range.count;
  switch (rule.action) {
    case Action::unify:
      if (range.count != 2) return;
      change_later(range.from, [&](Token& token) { replace_readings(token, agreeing->first); });
      change_later(range.from + 1, [&](Token& token) { replace_readings(token, agreeing->second); });
      return;
    case Action::remove:
      if (rule.new_readings.empty() && rule.choice.regex)
        change_in_place(range.from, [&](Token& token) { remove_tags(token, *rule.choice.regex); });
      for (int i = 0; fits && i < range.count; ++i) {
        change_in_place(range.from + i,
                        [&](Token& token) { remove_reading(token, rule.new_readings[i].first, rule.new_readings[i].second); });
      }
      return;
    case Action::add:
      for (int i = 0; fits && i < range.count; ++i) {
        change_in_place(range.from + i, [&](Token& token) {
          add_reading(token, completed_reading(token, rule.new_readings[i].first, rule.new_readings[i].second));
        });
      }
      return;
    case Action::ignore_spelling:
      for (int i = 0; i < range.count; ++i) change_in_place(range.from + i, [](Token& token) { token.ignored_by_speller = true; });
      return;
    case Action::filterall:
      for (int i = 0; i < range.count; ++i)
        change_later(range.from + i, [&](Token& token) { keep_tags(token, element_choice(rule, matcher.match(), range, i)); });
      return;
    case Action::filter:
      if (has_tag_like(current(range.from), *rule.choice.regex))
        change_later(range.from, [&](Token& token) { keep_tags(token, rule.choice); });
      return;
    case Action::select:
      change_later(range.from, [&](Token& token) { keep_tags(token, rule.choice); });
      return;
    case Action::replace:
      if (rule.new_readings.empty()) change_later(range.from, [&](Token& token) { set_tag(token, rule.choice.tag); });
      for (int i = 0; fits && i < range.count; ++i) {
        change_later(range.from + i, [&](Token& token) {
          replace_readings(token, {completed_reading(token, rule.new_readings[i].first, rule.new_readings[i].second)});
        });
      }
      return;
  }
}

void Disambiguator::State::apply_rule(const DisambiguationRule& rule, std::size_t number) {
  const int limit = matcher.start_limit(rule.pattern);
  for (int start = candidates.next_start(number, 0, limit); start < limit; start = candidates.next_start(number, start + 1, limit)) {
    if (!matcher.match_at(rule.pattern, start)) continue;
    std::optional<AgreeingReadings> agreeing;
    if (rule.action == Action::unify && !(agreeing = agree(rule.pattern))) continue;
    if (is_kept_by_filter(rule) && !hits_antipattern(rule)) act(rule, agreeing);
  }
  for (auto& [position, token] : pending) {
    word(position) = std::move(token);
    replaced[position] = true;
    changed(position);
  }
  pending.clear();
}

void Disambiguator::State::apply_rules(Sentence& target) {
  sentence = &target;
  tests.words.trim();
  tests.tags.trim();
  tests.chunks.trim();
  index.trim();
  replaced.assign(target.words.size(), false);
  for (std::size_t i = 0; i < target.words.size(); ++i) {
    replaced[i] = target.words[i] >= target.raw_tokens.size() ||
                  target.tokens[target.words[i]].readings != target.raw_tokens[target.words[i]].readings;
  }
  view.assign(target);
  candidates.collect(view);
  for (std::size_t number = 0; candidates.next(number); ++number) apply_rule(loaded.rules[number], number);
}

Disambiguator::Disambiguator(const std::filesystem::path& data, const Tagger& tagger, const Synthesizer& synthesizer,
                             const Speller& speller)
    : state_(std::make_unique<State>(data, tagger, synthesizer, speller)) {}

Disambiguator::~Disambiguator() = default;

void Disambiguator::disambiguate(Sentence& sentence) const {
  state_->multiwords.apply(sentence);
  if (!sentence.words.empty()) state_->apply_rules(sentence);
}
