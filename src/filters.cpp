#include "filters.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <ctime>
#include <map>
#include <ranges>
#include <unordered_map>

#include "adverbs.hpp"
#include "regex.hpp"
#include "segmentation.hpp"
#include "unicode.hpp"

namespace {

using std::chrono::sys_days;
using std::chrono::weekday;
using std::chrono::year_month_day;

constexpr std::size_t suggestion_limit = 10;
constexpr std::array<std::string_view, 12> month_prefixes = {"jan", "feb", "mar", "apr", "may", "jun",
                                                             "jul", "aug", "sep", "oct", "nov", "dec"};
constexpr std::array<std::string_view, 7> weekday_prefixes = {"su", "mo", "tu", "we", "th", "fr", "sa"};
constexpr std::array<std::string_view, 7> weekday_names = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};

std::string_view argument(const FilterCall& call, std::string_view key) {
  const auto found = std::ranges::find(call.arguments, key, &std::pair<std::string, std::string>::first);
  return found == call.arguments.end() ? std::string_view() : std::string_view(found->second);
}

std::optional<int> parse_int(std::string_view text) {
  int value = 0;
  const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (error != std::errc() || end != text.data() + text.size()) return std::nullopt;
  return value;
}

std::optional<std::size_t> referenced_index(const FilterCall& call, std::string_view reference) {
  const auto number = parse_int(reference);
  if (!number) return std::nullopt;
  int index = -1;
  for (const int position : call.token_positions | std::views::take(std::max(*number, 0))) index += position;
  if (index < 0 || static_cast<std::size_t>(index) >= call.pattern_tokens.size()) return std::nullopt;
  return index;
}

std::string_view text_argument(const FilterCall& call, std::string_view key) {
  const auto value = argument(call, key);
  if (!value.starts_with('\\')) return value;
  const auto index = referenced_index(call, value.substr(1));
  return index ? view(call.pattern_tokens[*index]->text) : std::string_view();
}

std::string_view matched_text(const Match& match, const Sentence& sentence) {
  return sentence.text.substr(match.from - sentence.offset, match.to - match.from);
}

void add_unique(std::vector<std::string>& list, std::string text) {
  if (!std::ranges::contains(list, text)) list.push_back(std::move(text));
}

std::string_view ordinal_suffix(std::string_view number) {
  if (number.ends_with("11") || number.ends_with("12") || number.ends_with("13")) return "th";
  if (number.ends_with('1')) return "st";
  if (number.ends_with('2')) return "nd";
  if (number.ends_with('3')) return "rd";
  return "th";
}

template <std::size_t size>
std::optional<unsigned> prefix_index(const std::array<std::string_view, size>& prefixes, std::string_view text) {
  const std::string lower = lowercase(text);
  const auto found = std::ranges::find_if(prefixes, [&](std::string_view prefix) { return lower.starts_with(prefix); });
  if (found == prefixes.end()) return std::nullopt;
  return found - prefixes.begin();
}

struct Date {
  int year;
  int month;
  int day;
  auto operator<=>(const Date&) const = default;
};

constexpr Date last_julian_date{1582, 10, 4};
constexpr Date first_gregorian_date{1582, 10, 15};

Date today() {
  const std::time_t now = std::time(nullptr);
  std::tm local{};
  localtime_r(&now, &local);
  return {local.tm_year + 1900, local.tm_mon + 1, local.tm_mday};
}

sys_days julian_days(const Date& date) {
  constexpr int unix_epoch_julian_day = 2440588;
  const int before_march = date.month < 3 ? 1 : 0;
  const int year = date.year + 4800 - before_march;
  const int month = date.month + 12 * before_march - 3;
  return sys_days(std::chrono::days(date.day + (153 * month + 2) / 5 + 365 * year + year / 4 - 32083 - unix_epoch_julian_day));
}

std::optional<weekday> weekday_of(const Date& date) {
  if (date.year < 1 || date.month < 1 || date.day < 1) return std::nullopt;
  if (date >= first_gregorian_date) {
    const year_month_day calendar{std::chrono::year(date.year), std::chrono::month(date.month), std::chrono::day(date.day)};
    if (!calendar.ok()) return std::nullopt;
    return weekday(sys_days(calendar));
  }
  if (date > last_julian_date || date.month > 12) return std::nullopt;
  const Date next_month = date.month == 12 ? Date{date.year + 1, 1, 1} : Date{date.year, date.month + 1, 1};
  if (julian_days(date) >= julian_days(next_month)) return std::nullopt;
  return weekday(julian_days(date));
}

sys_days overflowing_days(const Date& date) {
  const auto month = std::chrono::year(date.year) / std::chrono::January + std::chrono::months(date.month - 1);
  return sys_days(month / 1) + std::chrono::days(date.day - 1);
}

std::optional<Date> parse_date(std::string_view year, std::string_view month, std::string_view day) {
  const auto year_number = parse_int(year);
  auto month_number = parse_int(month);
  if (!month_number) {
    if (const auto index = prefix_index(month_prefixes, month)) month_number = *index + 1;
  }
  const auto day_number = parse_int(day.substr(0, day.find_first_not_of("0123456789")));
  if (!year_number || !month_number || !day_number) return std::nullopt;
  return Date{*year_number, *month_number, *day_number};
}

std::array<std::string_view, 3> split_date(std::string_view text) {
  const auto first = std::min(text.find('-'), text.size());
  const auto second = std::min(text.find('-', first + 1), text.size());
  if (second == text.size()) return {};
  return {text.substr(0, first), text.substr(first + 1, second - first - 1), text.substr(second + 1)};
}

bool written_last_year(const std::optional<Date>& date) {
  const Date now = today();
  return now.month == 1 && date && weekday_of(*date) && date->month != 12 && date->year + 1 == now.year;
}

std::optional<int> nearest_day_on(weekday wanted, const Date& date) {
  for (int difference = 1; difference < 7; ++difference) {
    for (const int day : {date.day - difference, date.day + difference}) {
      if (weekday_of({date.year, date.month, day}) == wanted) return day;
    }
  }
  return std::nullopt;
}

}  // namespace

struct RuleFilters::State {
  using Filter = std::optional<Match> (State::*)(Match, const FilterCall&);

  State(const std::filesystem::path& data, const Tagger& tagger, const Speller& speller)
      : tagger(tagger), speller(speller), segmenter(data, tagger) {}

  static const std::map<std::string_view, Filter>& filters();

  std::optional<Match> date_range(Match match, const FilterCall& call);
  std::optional<Match> adverb(Match match, const FilterCall& call);
  std::optional<Match> date_check(Match match, const FilterCall& call);
  std::optional<Match> number_in_word(Match match, const FilterCall& call);
  std::optional<Match> suppress_misspelled(Match match, const FilterCall& call);
  std::optional<Match> find_suggestions(Match match, const FilterCall& call);
  std::optional<Match> future_date(Match match, const FilterCall& call);
  std::optional<Match> new_year(Match match, const FilterCall& call);
  std::optional<Match> new_year_full_date(Match match, const FilterCall& call);
  std::optional<Match> partial_tag(Match match, const FilterCall& call);
  std::optional<Match> ordinal(Match match, const FilterCall& call);
  std::optional<Match> apostrophe_type(Match match, const FilterCall& call);
  std::optional<Match> regex_antipattern(Match match, const FilterCall& call);
  std::optional<Match> multitoken_spelling(Match match, const FilterCall& call);
  std::optional<Match> underline_spaces(Match match, const FilterCall& call);

  const Regex& regex(std::string_view pattern);
  bool spelled_correctly(std::string_view text) const;
  bool all_uppercase(std::string_view text) const { return !lowercase_letter.find(text); }
  bool has_tag(std::string_view word, const Regex& tag) const;
  std::size_t first_real_word(const Sentence& sentence) const;
  std::vector<std::string> similar_words_with_tag(std::string_view word, const FilterCall& call);

  const Tagger& tagger;
  const Speller& speller;
  Segmenter segmenter;
  std::unordered_map<std::string, Regex> regexes;
  Regex digit{"[0-9]"};
  Regex non_digit{"[^0-9]"};
  Regex plain_number{R"([\d\s.,]*\d)"};
  Regex lowercase_letter{R"((?=\p{L})\p{Lowercase})"};
  Regex capitalized{R"(\p{Uppercase}(?:\P{L}|\p{Lowercase})*)"};
  Regex not_a_word{R"([^\p{L}]+)"};
  Regex year_placeholder{R"(\{realYear\})", Regex::Case::insensitive};
  Regex suggestion_placeholder{R"(\{suggestion\})", Regex::Case::insensitive};
};

const std::map<std::string_view, RuleFilters::State::Filter>& RuleFilters::State::filters() {
  static const std::map<std::string_view, Filter> table = {
      {"org.languagetool.rules.DateRangeChecker", &State::date_range},
      {"org.languagetool.rules.UnderlineSpacesFilter", &State::underline_spaces},
      {"org.languagetool.rules.en.AdverbFilter", &State::adverb},
      {"org.languagetool.rules.en.DateCheckFilter", &State::date_check},
      {"org.languagetool.rules.en.EnglishNumberInWordFilter", &State::number_in_word},
      {"org.languagetool.rules.en.EnglishSuppressMisspelledSuggestionsFilter", &State::suppress_misspelled},
      {"org.languagetool.rules.en.FindSuggestionsFilter", &State::find_suggestions},
      {"org.languagetool.rules.en.FutureDateFilter", &State::future_date},
      {"org.languagetool.rules.en.NewYearDateFilter", &State::new_year},
      {"org.languagetool.rules.en.NoDisambiguationEnglishPartialPosTagFilter", &State::partial_tag},
      {"org.languagetool.rules.en.OrdinalSuffixFilter", &State::ordinal},
      {"org.languagetool.rules.en.YMDNewYearDateFilter", &State::new_year_full_date},
      {"org.languagetool.rules.patterns.ApostropheTypeFilter", &State::apostrophe_type},
      {"org.languagetool.rules.patterns.RegexAntiPatternFilter", &State::regex_antipattern},
      {"org.languagetool.rules.spelling.multitoken.MultitokenSpellerFilter", &State::multitoken_spelling},
  };
  return table;
}

const Regex& RuleFilters::State::regex(std::string_view pattern) {
  return regexes.try_emplace(std::string(pattern), pattern).first->second;
}

bool RuleFilters::State::spelled_correctly(std::string_view text) const {
  return std::ranges::none_of(segmenter.tokens(text), [&](std::string_view token) { return speller.misspelled(token); });
}

bool RuleFilters::State::has_tag(std::string_view word, const Regex& tag) const {
  return std::ranges::any_of(tagger.tag(intern(word)),
                             [&](const Reading& reading) { return reading.tag != Symbol::none && tag.matches(view(reading.tag)); });
}

std::optional<Match> RuleFilters::State::date_range(Match match, const FilterCall& call) {
  const auto first = parse_int(text_argument(call, "x"));
  const auto second = parse_int(text_argument(call, "y"));
  if (!first || !second || *first < *second) return std::nullopt;
  return match;
}

std::optional<Match> RuleFilters::State::adverb(Match match, const FilterCall& call) {
  const auto adjective = adjective_of(text_argument(call, "adverb"));
  if (!adjective.empty()) match.suggestions = {std::string(adjective) + ' ' + std::string(text_argument(call, "noun"))};
  return match;
}

std::optional<Match> RuleFilters::State::date_check(Match match, const FilterCall& call) {
  const auto full_date = argument(call, "date");
  const auto year_reference = argument(call, "year");
  const auto weekday_index = referenced_index(call, argument(call, "weekDay"));
  const auto day_index = referenced_index(call, full_date.empty() ? argument(call, "day") : full_date);
  const auto month_index = referenced_index(call, full_date.empty() ? argument(call, "month") : full_date);
  if (!weekday_index || !day_index || !month_index) return std::nullopt;
  const auto year_index = year_reference.empty() ? day_index : referenced_index(call, year_reference);
  if (!year_index) return std::nullopt;

  const auto text = [&](std::size_t index) { return view(call.pattern_tokens[index]->text); };
  const std::string current_year = std::to_string(today().year);
  const auto [year, month, day] =
      !full_date.empty()
          ? split_date(text(*day_index))
          : std::array{year_reference.empty() ? std::string_view(current_year) : text(*year_index), text(*month_index), text(*day_index)};
  const auto date = parse_date(year, month, day);
  const auto written_weekday = prefix_index(weekday_prefixes, text(*weekday_index));
  if (!date || !written_weekday) return std::nullopt;
  const weekday wanted(*written_weekday);
  const auto actual = weekday_of(*date);
  if (!actual || *actual == wanted) return std::nullopt;

  const auto full_date_with = [&](std::string_view new_year, std::string_view new_day) {
    return std::string(new_year) + '-' + std::string(month) + '-' + std::string(new_day);
  };
  const auto underline = [&](std::size_t first, std::size_t last) {
    match.from = call.sentence.offset + call.pattern_tokens[first]->start;
    match.to = call.sentence.offset + call.pattern_tokens[last]->end;
  };
  if (weekday_of({today().year, date->month, date->day}) == wanted) {
    underline(*year_index, *year_index);
    match.suggestions = {full_date.empty() ? current_year : full_date_with(current_year, day)};
    return match;
  }

  const auto [first, last] = std::minmax(*weekday_index, *day_index);
  underline(first, last);
  const auto phrase_with = [&](std::size_t replaced, std::string_view replacement) {
    std::string phrase;
    for (std::size_t index = first; index <= last; ++index) {
      if (index != first && call.pattern_tokens[index]->whitespace_before != Symbol::none) phrase += ' ';
      phrase += index == replaced ? replacement : text(index);
    }
    return phrase;
  };
  const std::string_view name = weekday_names[actual->c_encoding()];
  const bool shout = !capitalized.matches(text(*weekday_index)) && all_uppercase(text(*weekday_index));
  match.suggestions = {phrase_with(*weekday_index, shout ? uppercase(name) : name)};
  if (const auto corrected = nearest_day_on(wanted, *date)) {
    std::string new_day = std::to_string(*corrected);
    if (!full_date.empty()) {
      new_day = full_date_with(year, new_day);
    } else if (!plain_number.matches(day)) {
      new_day += ordinal_suffix(new_day);
    }
    add_unique(match.suggestions, phrase_with(*day_index, new_day));
  }
  return match;
}

std::optional<Match> RuleFilters::State::number_in_word(Match match, const FilterCall& call) {
  const std::string word(text_argument(call, "word"));
  std::string with_letter_o = word;
  std::ranges::replace(with_letter_o, '0', 'o');
  const std::string without_digits = digit.replace_all(word, "");
  match.suggestions.clear();
  if (with_letter_o != word && !speller.misspelled(with_letter_o)) match.suggestions.push_back(with_letter_o);
  if (!speller.misspelled(without_digits)) match.suggestions.push_back(without_digits);
  if (match.suggestions.empty()) match.suggestions = speller.suggest(without_digits);
  if (match.suggestions.empty()) return std::nullopt;
  return match;
}

std::optional<Match> RuleFilters::State::suppress_misspelled(Match match, const FilterCall&) {
  std::erase_if(match.suggestions, [&](const std::string& suggestion) { return !spelled_correctly(suggestion); });
  if (match.suggestions.empty()) return std::nullopt;
  return match;
}

std::vector<std::string> RuleFilters::State::similar_words_with_tag(std::string_view word, const FilterCall& call) {
  const Regex& wanted_tag = regex(argument(call, "desiredPostag"));
  const auto unwanted = argument(call, "removeSuggestionsRegexp");
  const bool shout = all_uppercase(word);
  const bool capitalize = capitalized.matches(word);
  std::vector<std::string> words;
  for (const std::string& similar : tagger.similar_words(word)) {
    if (words.size() == 2 * suggestion_limit) break;
    if (similar == word || !has_tag(similar, wanted_tag)) continue;
    if (std::ranges::contains(words, similar) || std::ranges::contains(words, lowercase(similar))) continue;
    if (!unwanted.empty() && regex(unwanted).matches(similar)) continue;
    std::string cased = shout ? uppercase(similar) : similar;
    words.push_back(capitalize ? uppercase_first(cased) : cased);
  }
  return words;
}

std::optional<Match> RuleFilters::State::find_suggestions(Match match, const FilterCall& call) {
  const auto source = argument(call, "wordFrom");
  const auto marked = [&](const Token* token) { return !token->sentence_start && call.sentence.offset + token->start >= match.from; };
  const auto index = source == "marker" ? std::ranges::find_if(call.pattern_tokens, marked) - call.pattern_tokens.begin()
                                        : parse_int(source).value_or(0) - 1;
  if (index < 0 || static_cast<std::size_t>(index) >= call.pattern_tokens.size()) return std::nullopt;

  const auto words = similar_words_with_tag(view(call.pattern_tokens[index]->text), call);
  std::vector<std::string> suggestions;
  bool expanded = false;
  for (const std::string& suggestion : match.suggestions) {
    if (!suggestion_placeholder.find(suggestion)) {
      add_unique(suggestions, suggestion);
      continue;
    }
    expanded = true;
    for (const std::string& word : words) {
      if (suggestions.size() >= suggestion_limit) break;
      suggestions.push_back(suggestion_placeholder.replace_all(suggestion, word));
    }
  }
  if (!expanded) {
    for (const std::string& word : words) {
      if (suggestions.size() >= suggestion_limit) break;
      add_unique(suggestions, word);
    }
  }
  if (const auto unchanged = std::ranges::find(suggestions, matched_text(match, call.sentence)); unchanged != suggestions.end())
    suggestions.erase(unchanged);
  match.suggestions.clear();
  for (std::string& suggestion : suggestions) add_unique(match.suggestions, std::move(suggestion));
  return match;
}

std::optional<Match> RuleFilters::State::future_date(Match match, const FilterCall& call) {
  const auto date = parse_date(text_argument(call, "year"), text_argument(call, "month"), text_argument(call, "day"));
  if (!date || overflowing_days(*date) <= overflowing_days(today())) return std::nullopt;
  return match;
}

std::optional<Match> RuleFilters::State::new_year(Match match, const FilterCall& call) {
  if (!written_last_year(parse_date(text_argument(call, "year"), text_argument(call, "month"), text_argument(call, "day"))))
    return std::nullopt;
  for (std::string& suggestion : match.suggestions) suggestion = year_placeholder.replace_all(suggestion, std::to_string(today().year));
  return match;
}

std::optional<Match> RuleFilters::State::new_year_full_date(Match match, const FilterCall& call) {
  const auto [year, month, day] = split_date(text_argument(call, "date"));
  if (!written_last_year(parse_date(year, month, day))) return std::nullopt;
  match.suggestions = {std::to_string(today().year) + '-' + std::string(month) + '-' + std::string(day)};
  return match;
}

std::optional<Match> RuleFilters::State::partial_tag(Match match, const FilterCall& call) {
  const auto index = static_cast<std::size_t>(parse_int(argument(call, "no")).value_or(0)) - 1;
  if (index >= call.pattern_tokens.size()) return std::nullopt;
  const auto word = view(call.pattern_tokens[index]->text);
  Regex::Groups groups;
  if (!regex("^(?:" + std::string(argument(call, "regexp")) + ")$").find(word, 0, groups)) return std::nullopt;
  const auto [start, end] = groups[1];
  if (!has_tag(word.substr(start, end - start), regex(argument(call, "postag_regexp")))) return std::nullopt;
  return match;
}

std::optional<Match> RuleFilters::State::ordinal(Match match, const FilterCall&) {
  if (match.suggestions.empty()) return std::nullopt;
  std::string number = non_digit.replace_all(match.suggestions.front(), "");
  number += ordinal_suffix(number);
  match.suggestions = {std::move(number)};
  return match;
}

std::optional<Match> RuleFilters::State::apostrophe_type(Match match, const FilterCall& call) {
  const auto index = static_cast<std::size_t>(parse_int(argument(call, "wordFrom")).value_or(0)) - 1;
  if (index >= call.pattern_tokens.size()) return std::nullopt;
  const bool wanted = argument(call, "hasTypographicalApostrophe") == "true";
  if (call.pattern_tokens[index]->typographic_apostrophe != wanted) return std::nullopt;
  return match;
}

std::optional<Match> RuleFilters::State::regex_antipattern(Match match, const FilterCall& call) {
  const auto from = match.from - call.sentence.offset;
  const auto to = match.to - call.sentence.offset;
  for (const auto part : argument(call, "antipatterns") | std::views::split('|')) {
    const Regex& antipattern = regex(std::string_view(part));
    Regex::Groups groups;
    for (std::size_t position = 0; antipattern.find(call.sentence.text, position, groups); position = groups[0].second) {
      const auto [start, end] = groups[0];
      if ((start <= to && end >= to) || (start <= from && end >= from)) return std::nullopt;
    }
  }
  return match;
}

std::size_t RuleFilters::State::first_real_word(const Sentence& sentence) const {
  std::size_t index = 1;
  while (index < sentence.words.size() && not_a_word.matches(view(sentence.tokens[sentence.words[index]].text))) ++index;
  return index;
}

std::optional<Match> RuleFilters::State::multitoken_spelling(Match match, const FilterCall& call) {
  if (std::ranges::all_of(call.pattern_tokens, &Token::ignored_by_speller)) return std::nullopt;
  const auto underlined = matched_text(match, call.sentence);
  const auto phrases = speller.suggest_multitoken(underlined, spelled_correctly(underlined));
  const bool shout = utf16_length(underlined) > 4 && all_uppercase(underlined);
  const bool capitalize = call.first_word == first_real_word(call.sentence);
  match.suggestions.clear();
  for (const std::string& phrase : phrases) {
    std::string cased = shout ? uppercase(phrase) : capitalize && phrase == lowercase(phrase) ? uppercase_first(phrase) : phrase;
    if ((shout || capitalize) && cased == underlined) continue;
    add_unique(match.suggestions, std::move(cased));
  }
  if (match.suggestions.empty()) return std::nullopt;
  return match;
}

std::optional<Match> RuleFilters::State::underline_spaces(Match match, const FilterCall& call) {
  const auto from = match.from - call.sentence.offset;
  const auto to = match.to - call.sentence.offset;
  for (const Token& token : call.sentence.tokens) {
    if (!token.whitespace) continue;
    if (token.end == from) match.from = call.sentence.offset + token.start;
    if (token.start == to && token.end < call.sentence.text.size()) match.to = call.sentence.offset + token.end;
  }
  return match;
}

RuleFilters::RuleFilters(const std::filesystem::path& data, const Tagger& tagger, const Speller& speller)
    : state_(std::make_unique<State>(data, tagger, speller)) {}

RuleFilters::~RuleFilters() = default;

bool RuleFilters::supports(std::string_view java_class) { return State::filters().contains(java_class); }

std::optional<Match> RuleFilters::apply(std::string_view java_class, Match match, const FilterCall& call) const {
  return ((*state_).*State::filters().at(java_class))(std::move(match), call);
}
