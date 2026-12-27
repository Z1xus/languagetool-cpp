#include <algorithm>
#include <ranges>
#include <unordered_map>

#include "filters.hpp"
#include "pattern_index.hpp"
#include "pattern_loader.hpp"
#include "pattern_matcher.hpp"
#include "pattern_suggestion.hpp"
#include "patterns.hpp"
#include "rules_text.hpp"
#include "unicode.hpp"

namespace {

constexpr std::size_t longest_regex_sentence = 2000;
constexpr int default_repetition_distance = 60;
constexpr std::string_view regex_antipattern_filter = "org.languagetool.rules.patterns.RegexAntiPatternFilter";

bool encloses(const Match& outer, const Match& inner) { return inner.from >= outer.from && inner.to <= outer.to; }

bool touches(const Match& first, const Match& second) { return first.from <= second.to && second.from <= first.to; }

template <typename Redundant>
void drop_following(std::vector<Match>& matches, Redundant redundant) {
  if (matches.size() < 2) return;
  std::ranges::stable_sort(matches, {}, &Match::from);
  std::size_t kept = 0;
  for (std::size_t i = 1; i < matches.size(); ++i) {
    if (redundant(matches[kept], matches[i])) continue;
    if (++kept != i) matches[kept] = std::move(matches[i]);
  }
  matches.resize(kept + 1);
}

std::string expand_groups(const SuggestionText& text, std::span<const std::string> groups) {
  std::string expanded;
  std::size_t next_reference = 0;
  for (std::size_t i = 0; i < text.text.size(); ++i) {
    const bool is_reference = text.text[i] == '\\' && i + 1 < text.text.size() && text.text[i + 1] >= '0' && text.text[i + 1] <= '9';
    if (!is_reference) {
      expanded += text.text[i];
      continue;
    }
    const auto number = static_cast<std::size_t>(text.text[++i] - '0');
    const std::string value = number < groups.size() ? groups[number] : std::string();
    const auto* reference = next_reference < text.references.size() ? &text.references[next_reference++] : nullptr;
    if (reference && reference->text_regex && reference->text_replacement) {
      expanded += convert_case(reference->conversion, reference->text_regex->replace_first(value, *reference->text_replacement), value);
    } else {
      expanded += value;
    }
  }
  return expanded;
}

bool hits_regex_antipattern(const std::vector<Regex>& antipatterns, std::string_view text, std::size_t from, std::size_t to) {
  Regex::Groups groups;
  for (const auto& antipattern : antipatterns) {
    for (std::size_t start = 0; start <= text.size() && antipattern.find(text, start, groups);) {
      const auto [found_from, found_to] = groups[0];
      if ((found_from <= to && found_to >= to) || (found_from <= from && found_to >= from)) return true;
      start = std::max(found_to, start + 1);
    }
  }
  return false;
}

}  // namespace

struct PatternRules::State {
  struct RuleRun {
    const GrammarRule* rule;
    std::size_t number;
    const Sentence& sentence;
    const SentenceView& words;
    PatternMatcher& matcher;
  };
  struct RepeatedGroup {
    std::string id;
    int minimum_previous = 0;
    int longest_distance = 0;
    std::vector<int> distances;
    int previous_word = 0;
    std::vector<Match> matches;
  };

  State(const std::filesystem::path& data, const Tagger& tagger, const Synthesizer& synthesizer, const Speller& speller)
      : filters(data, tagger, speller),
        rules(load_grammar(data, tests)),
        index(tests, indexed_patterns()),
        candidates(index),
        forms(tagger, synthesizer),
        writer(forms),
        view(tests),
        raw_view(tests),
        matcher(view, forms),
        raw_matcher(raw_view, forms) {
    for (std::size_t number = 0; number < rules.size(); ++number) classify(number);
  }

  std::vector<const TokenPattern*> indexed_patterns() const {
    return rules | std::views::transform([](const GrammarRule& rule) { return rule.uses_raw_tags ? nullptr : &rule.pattern; }) |
           std::ranges::to<std::vector>();
  }

  void classify(std::size_t number);
  void check_sentence(const Sentence& sentence, std::vector<Match>& output);
  void check_rule(const RuleRun& run, std::vector<Match>& output);
  void collect_matches(const RuleRun& run);
  bool immunize(const RuleRun& run);
  void check_regex(std::size_t number, const Sentence& sentence, std::vector<Match>& output) const;
  void finish_repetitions(const Sentence& sentence, int word_offset, std::vector<Match>& output);

  RuleFilters filters;
  PatternTests tests;
  std::vector<GrammarRule> rules;
  PatternIndex index;
  PatternCandidates candidates;
  TokenForms forms;
  SuggestionWriter writer;
  SentenceView view;
  SentenceView raw_view;
  PatternMatcher matcher;
  PatternMatcher raw_matcher;
  std::unordered_map<std::size_t, std::vector<Regex>> regex_antipatterns;
  std::vector<RepeatedGroup> repeated;
  std::vector<int> repeated_group;
  std::vector<Match> found;
  std::vector<bool> immunized;
};

void PatternRules::State::classify(std::size_t number) {
  const auto& rule = rules[number];
  repeated_group.push_back(-1);
  if (rule.regex && rule.filter && rule.filter->java_class == regex_antipattern_filter) {
    for (const auto& [name, value] : rule.filter->arguments) {
      if (name != "antipatterns") continue;
      for (const auto part : value | std::views::split('|')) regex_antipatterns[number].emplace_back(std::string_view(part));
    }
  }
  if (rule.minimum_previous_matches == 0) return;
  auto group = std::ranges::find(repeated, rule.id, &RepeatedGroup::id);
  if (group == repeated.end()) {
    const int distance = rule.distance_tokens < 1 ? default_repetition_distance * rule.minimum_previous_matches : rule.distance_tokens;
    group = repeated.insert(repeated.end(), {rule.id, rule.minimum_previous_matches, distance, {}, 0, {}});
  }
  repeated_group.back() = static_cast<int>(group - repeated.begin());
}

void PatternRules::State::collect_matches(const RuleRun& run) {
  found.clear();
  const auto& rule = *run.rule;
  const int limit = run.matcher.start_limit(rule.pattern);
  for (int start = candidates.next_start(run.number, 0, limit); start < limit;
       start = candidates.next_start(run.number, start + 1, limit)) {
    if (!run.matcher.match_at(rule.pattern, start)) continue;
    const auto& match = run.matcher.match();
    auto written = writer.write(rule, {run.sentence, run.words.tokens(), match});
    if (written && rule.filter) {
      const auto matched_words = run.words.tokens().subspan(match.first, match.last - match.first + 1);
      written =
          filters.apply(rule.filter->java_class, std::move(*written),
                        {run.sentence, static_cast<std::uint32_t>(match.first), matched_words, match.positions, rule.filter->arguments});
    }
    if (written) found.push_back(std::move(*written));
  }
  drop_following(found, encloses);
}

bool PatternRules::State::immunize(const RuleRun& run) {
  immunized.assign(run.words.size(), false);
  bool any = false;
  for (const auto& antipattern : run.rule->antipatterns) {
    const int limit = run.matcher.start_limit(*antipattern);
    for (int start = 0; start < limit; ++start) {
      if (!run.matcher.match_at(*antipattern, start)) continue;
      const auto range = action_range(*antipattern, run.matcher.match(), run.words.size());
      for (int position = range.from; position < range.from + range.count; ++position) immunized[position] = any = true;
    }
  }
  return any;
}

void PatternRules::State::check_rule(const RuleRun& run, std::vector<Match>& output) {
  collect_matches(run);
  if (!found.empty() && immunize(run)) {
    run.matcher.immunize(&immunized);
    collect_matches(run);
    run.matcher.immunize(nullptr);
  }
  const int group = repeated_group[run.number];
  (group == -1 ? output : repeated[group].matches).append_range(found | std::views::as_rvalue);
}

void PatternRules::State::check_regex(std::size_t number, const Sentence& sentence, std::vector<Match>& output) const {
  const auto& rule = rules[number];
  const auto antipatterns = regex_antipatterns.find(number);
  Regex::Groups groups;
  for (std::size_t start = 0; start <= sentence.text.size() && rule.regex->regex->find(sentence.text, start, groups);) {
    start = std::max(groups[0].second, start + 1);
    const auto [from, to] = groups[rule.regex->marked_group];
    if (from == Regex::unset ||
        (antipatterns != regex_antipatterns.end() && hits_regex_antipattern(antipatterns->second, sentence.text, from, to)))
      continue;
    std::vector<std::string> texts;
    for (const auto& [group_from, group_to] : groups)
      texts.emplace_back(group_from == Regex::unset ? std::string_view() : sentence.text.substr(group_from, group_to - group_from));
    const auto original = sentence.text.substr(from, to - from);
    const SuggestionCase letter_case{false, from == 0 && rules::starts_with_uppercase(original)};
    const auto text = expand_groups(rule.message, texts) + expand_groups(rule.suggestions, texts);
    output.push_back({rule.full_id, static_cast<std::uint32_t>(sentence.offset + from), static_cast<std::uint32_t>(sentence.offset + to),
                      extract_suggestions(text, original, letter_case), rule.priority});
  }
}

void PatternRules::State::finish_repetitions(const Sentence& sentence, int word_offset, std::vector<Match>& output) {
  for (auto& group : repeated) {
    drop_following(group.matches, touches);
    for (auto& match : group.matches) {
      const auto words = view.tokens();
      const auto first = std::ranges::find_if(words, [&](const Token* word) { return sentence.offset + word->start >= match.from; });
      const int position = word_offset + static_cast<int>(first - words.begin());
      const bool repeats = static_cast<int>(group.distances.size()) >= group.minimum_previous;
      group.distances.push_back(position - group.previous_word);
      group.previous_word = position;
      int distance = 0;
      for (const int step : group.distances | std::views::reverse | std::views::take(group.minimum_previous)) distance += step;
      if (repeats && distance < group.longest_distance) output.push_back(std::move(match));
    }
    group.matches.clear();
  }
}

void PatternRules::State::check_sentence(const Sentence& sentence, std::vector<Match>& output) {
  tests.words.trim();
  tests.tags.trim();
  tests.chunks.trim();
  index.trim();
  view.assign(sentence);
  raw_view.assign_raw(sentence);
  candidates.collect(view);
  const bool regexes_allowed = utf16_length(sentence.text) <= longest_regex_sentence;
  for (std::size_t number = 0; candidates.next(number); ++number) {
    const auto& rule = rules[number];
    if (!rule.regex) {
      const bool raw = rule.uses_raw_tags;
      check_rule({&rule, number, sentence, raw ? raw_view : view, raw ? raw_matcher : matcher}, output);
    } else if (regexes_allowed) {
      check_regex(number, sentence, output);
    }
  }
}

PatternRules::PatternRules(const std::filesystem::path& data, const Tagger& tagger, const Synthesizer& synthesizer, const Speller& speller)
    : state_(std::make_unique<State>(data, tagger, synthesizer, speller)) {}

PatternRules::~PatternRules() = default;

void PatternRules::check(const Document& document, std::vector<Match>& matches) const {
  for (auto& group : state_->repeated) {
    group.distances.clear();
    group.previous_word = 0;
  }
  int word_offset = 0;
  for (const auto& sentence : document.sentences) {
    if (sentence.words.empty()) continue;
    state_->check_sentence(sentence, matches);
    state_->finish_repetitions(sentence, word_offset, matches);
    word_offset += static_cast<int>(sentence.words.size()) - 1;
  }
}
