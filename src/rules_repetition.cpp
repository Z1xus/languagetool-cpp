#include "rules_repetition.hpp"

#include <algorithm>
#include <array>
#include <initializer_list>
#include <unordered_set>

#include "regex.hpp"
#include "rules_text.hpp"
#include "unicode.hpp"

namespace rules {

namespace {

std::unordered_set<Symbol> symbols(std::initializer_list<std::string_view> words) {
  std::unordered_set<Symbol> set;
  for (const auto text : words) set.insert(intern(text));
  return set;
}

bool is_emoji(std::string_view text) {
  static const Regex astral("[\\x{10000}-\\x{10FFFF}]");
  static const Regex readable("[\\p{L}\\d\\p{P}\\p{Zs}]+");
  return astral.find(text) && !readable.matches(text);
}

bool is_word(std::string_view text) {
  static const Regex digits_and_spaces("(?:(?![\\x{10000}-\\x{10FFFF}])[\\p{Nd} ])*");
  return !is_emoji(text) && !digits_and_spaces.matches(text) && (!is_single_character(text) || is_letter(text));
}

bool has_any_tag_containing(const Token& token, std::initializer_list<std::string_view> parts) {
  return std::ranges::any_of(parts, [&](std::string_view part) { return has_tag_containing(token, part); });
}

bool doubles_grammatically(const Sentence& sentence, std::size_t i, std::string_view repeated) {
  const auto count = word_count(sentence);
  if (repeated == "her") {
    return i + 1 < count && has_tag_containing(word(sentence, i - 2), "VB") && has_tag_containing(word(sentence, i + 1), "NN");
  }
  if (repeated == "had") return has_any_tag_containing(word(sentence, i - 2), {"PRP", "NN"});
  if (repeated == "that") {
    return i + 1 < count && has_any_tag_containing(word(sentence, i + 1), {"MD", "NN", "PRP$", "JJ", "VBZ", "VBD"});
  }
  return repeated == "can" && has_tag_containing(word(sentence, i - 1), "NN");
}

bool belongs_to_next_word(std::string_view repeated, std::string_view next) {
  static constexpr std::array<std::pair<std::string_view, std::string_view>, 9> pairs{{{"did", "n't"},
                                                                                       {"do", "n't"},
                                                                                       {"does", "n't"},
                                                                                       {"hip", "hooray"},
                                                                                       {"bam", "bigelow"},
                                                                                       {"wild", "west"},
                                                                                       {"far", "away"},
                                                                                       {"so", "much"},
                                                                                       {"so", "many"}}};
  return std::ranges::contains(pairs, std::pair(repeated, next));
}

bool belongs_to_previous_words(const Sentence& sentence, std::size_t i, std::string_view repeated) {
  static const Regex login("log(ged|s)?|sign(ed|s)?");
  const auto before = view(word(sentence, i - 2).text);
  if (repeated == "s") return before == "'" || before == "’" || before == "`" || before == "´" || before == "‘";
  if (repeated == "in") return login.matches(before) || (i > 2 && login.matches(view(word(sentence, i - 3).text)));
  return (repeated == "a" || repeated == "on") && before == ".";
}

bool is_spelled_out(const Sentence& sentence, std::size_t i) {
  static const Regex single_letter("[a-zA-Z]");
  const auto is_single_letter = [&](std::size_t index) { return single_letter.matches(view(word(sentence, index).text)); };
  return i + 1 < word_count(sentence) && is_single_letter(i) && is_single_letter(i - 2) && is_single_letter(i + 1);
}

bool repeats_verb_and_name(const Sentence& sentence, std::size_t i, std::string_view verb, std::string_view name, std::string_view ending) {
  const auto previous = view(word(sentence, i - 1).text);
  const auto current = view(word(sentence, i).text);
  if ((previous == verb && current == name) || (previous == name && current == verb)) return true;
  return current.ends_with(ending) && view(word(sentence, 1).text) == name && view(word(sentence, 2).text) == name;
}

bool is_accepted_repetition(const Sentence& sentence, std::size_t i) {
  static const auto accepted =
      symbols({"aye",  "blah",     "mau",  "uh",   "paw",   "cha",   "yum",   "wop",   "woop",    "fnarr",  "fnar", "ha",   "omg",  "boo",
               "tick", "twinkle",  "ta",   "la",   "x",     "hi",    "ho",    "heh",   "jay",     "walla",  "sri",  "hey",  "hah",  "oh",
               "ouh",  "chop",     "ring", "beep", "bleep", "yeah",  "gout",  "quack", "meow",    "squawk", "whoa", "si",   "honk", "brum",
               "chi",  "santorio", "lapu", "chow", "shh",   "yummy", "boom",  "bye",   "ah",      "aah",    "bang", "woof", "wink", "yes",
               "tsk",  "hush",     "ding", "choo", "miu",   "tuk",   "yadda", "doo",   "sapiens", "tse",    "no",   "bora"});
  static const auto accepted_names = symbols({"Phi", "Li", "Xiao", "Duran", "Wagga", "Abdullah", "Nwe", "Pago", "Cao"});

  const Symbol current = word(sentence, i).text;
  const Symbol lower = lowercased(current);
  const Symbol next = i + 1 < word_count(sentence) ? lowercased(word(sentence, i + 1).text) : Symbol::none;
  if (accepted.contains(lower) || lower == next || lower == lowercased(word(sentence, i - 2).text)) return true;
  if (accepted_names.contains(current) && current == word(sentence, i - 1).text) return true;
  const auto repeated = view(lower);
  return (repeated == "wait" && i == 2) || belongs_to_next_word(repeated, view(next)) || doubles_grammatically(sentence, i, repeated) ||
         belongs_to_previous_words(sentence, i, repeated) || is_spelled_out(sentence, i) ||
         repeats_verb_and_name(sentence, i, "may", "May", "ay") || repeats_verb_and_name(sentence, i, "will", "Will", "ill");
}

struct LinkingWords {
  std::vector<std::string> adverbs;
  std::vector<std::string> expressions;
};

const LinkingWords* linking_words_like(std::string_view adverb) {
  static const std::array<LinkingWords, 4> groups{{
      {{"Besides", "Moreover", "Also", "Additionally", "Furthermore"}, {"In addition", "As well as"}},
      {{"Nonetheless", "Alternatively", "Nevertheless"}, {"Even so", "On the other hand"}},
      {{"Absolutely", "Clearly", "Obviously", "Definitely", "Indeed", "Importantly", "Undoubtedly"}, {}},
      {{"Especially", "Specifically", "Particularly"}, {}},
  }};
  const auto group = std::ranges::find_if(groups, [&](const LinkingWords& words) { return std::ranges::contains(words.adverbs, adverb); });
  return group == groups.end() ? nullptr : &*group;
}

std::vector<std::string> other_beginnings(const Token& token, const LinkingWords* linking_words) {
  static const Symbol pronoun = intern("PRP");
  const auto text = view(token.text);
  if (has_tag(token, pronoun)) {
    const auto continued = text == "I" ? std::string(text) : lowercase(text);
    return {"Furthermore, " + continued, "Likewise, " + continued, "Not only that, but " + continued};
  }
  if (!linking_words) return {};
  auto suggestions = linking_words->adverbs;
  std::erase(suggestions, text);
  suggestions.append_range(linking_words->expressions);
  return suggestions;
}

bool may_begin_repeatedly(std::string_view text) {
  static constexpr std::array<std::string_view, 11> exceptions{":", "–", "-", "✔️", "➡️", "—", "⭐️", "⚠️", "The", "A", "An"};
  return std::ranges::contains(exceptions, text);
}

bool is_complete_line(std::string_view text) {
  static const Regex complete_line("[^\\n\\r\\x{85}\\x{2028}\\x{2029}]+[.?!]");
  return complete_line.matches(trim(text));
}

}  // namespace

void check_word_repeat(const Sentence& sentence, std::vector<Match>& matches) {
  for (std::size_t i = 2; i < word_count(sentence); ++i) {
    const Token& previous = word(sentence, i - 1);
    const Token& token = word(sentence, i);
    if (lowercased(previous.text) != lowercased(token.text) || previous.immunized || token.immunized) continue;
    if (!is_word(view(token.text)) || is_accepted_repetition(sentence, i)) continue;
    matches.push_back({"ENGLISH_WORD_REPEAT_RULE",
                       sentence.offset + previous.start,
                       sentence.offset + token.end,
                       {std::string(view(previous.text))},
                       -1});
  }
}

void check_repeated_beginnings(const Document& document, std::vector<Match>& matches) {
  Symbol last = Symbol::none;
  Symbol before_last = Symbol::none;
  const Sentence* previous = nullptr;
  for (const Sentence& sentence : document.sentences) {
    const Symbol beginning = word_count(sentence) > 1 ? word(sentence, 1).text : Symbol::none;
    if (beginning == last && word_count(sentence) > 3) {
      const Token& token = word(sentence, 1);
      const auto text = view(beginning);
      const auto* linking_words = linking_words_like(text);
      const bool is_repeated_word = !is_single_character(text) || is_letter(text);
      const bool is_exception = may_begin_repeatedly(text) || may_begin_repeatedly(view(word(sentence, 2).text)) ||
                                may_begin_repeatedly(view(word(sentence, 3).text));
      if ((linking_words || before_last == beginning) && is_repeated_word && !is_exception && is_complete_line(previous->text)) {
        matches.push_back({"ENGLISH_WORD_REPEAT_BEGINNING_RULE", sentence.offset + token.start, sentence.offset + token.end,
                           other_beginnings(token, linking_words), -51});
      }
    }
    before_last = std::exchange(last, beginning);
    previous = &sentence;
  }
}

}  // namespace rules
