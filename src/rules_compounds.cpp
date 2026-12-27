#include "rules_compounds.hpp"

#include <unordered_map>
#include <unordered_set>

#include "regex.hpp"
#include "unicode.hpp"

namespace rules {

namespace {

constexpr std::size_t longest_compound = 5;

class ImmunePhrases {
 public:
  ImmunePhrases() {
    add({"'|’|`|´|‘", "re"});
    add({"@SENT_START|CC|PCT", "we|you|they|i|she|he|it", "well", "@VB.*"});
    add({"how", "well", "@VB.*"});
    add({"and|&", "co"});
    add({"power", "off", "key"});
    add({"see", "saw", "seen"});
    add({"forward", "looking", "@IN|TO"});
    add({"store", "front", "door|doors"});
    add({"from", "surface", "to", "surface"});
    add({"senior|junior", "year", "end"});
    add({"under", "investment", "banking"});
    add({"spring", "clean|cleans|cleaned|cleaning", "up|the|my|our|his|her"});
    add({"serie|series", "a"});
    add({"hard", "time", "@VBG"});
    add({"first", "ever", "green"});
    add({"*", ".", "com|io|de|nl|co|net|org|es"});
  }

  std::unordered_set<const Token*> find(const Sentence& sentence) const {
    std::unordered_set<const Token*> immune;
    for (std::size_t i = 0; i < word_count(sentence); ++i) {
      const auto candidates = phrases_.find(lowercased(word(sentence, i).text));
      if (candidates == phrases_.end()) continue;
      for (const auto& [elements, anchor] : candidates->second) {
        if (anchor > i || !matches(elements, sentence, i - anchor)) continue;
        for (std::size_t offset = 0; offset < elements.size(); ++offset) immune.insert(&word(sentence, i - anchor + offset));
      }
    }
    return immune;
  }

 private:
  struct Phrase {
    std::vector<std::string> elements;
    std::size_t anchor;
  };

  void add(std::vector<std::string> elements) {
    const auto names_one_word = [](const std::string& element) { return element != "*" && element[0] != '@' && !element.contains('|'); };
    const auto anchor = static_cast<std::size_t>(std::ranges::find_if(elements, names_one_word) - elements.begin());
    phrases_[intern(elements[anchor])].push_back({std::move(elements), anchor});
  }

  static bool matches(const std::vector<std::string>& elements, const Sentence& sentence, std::size_t first) {
    if (first + elements.size() > word_count(sentence)) return false;
    for (std::size_t i = 0; i < elements.size(); ++i) {
      if (!matches(elements[i], word(sentence, first + i))) return false;
    }
    return true;
  }

  static bool matches(const std::string& element, const Token& token) {
    const auto text = view(lowercased(token.text));
    if (element == "*") return !text.empty();
    if (element[0] != '@') return std::ranges::contains(split(element, '|'), text);
    const Regex tag(std::string_view(element).substr(1));
    return std::ranges::any_of(token.readings, [&](const Reading& reading) { return tag.matches(view(reading.tag)); });
  }

  std::unordered_map<Symbol, std::vector<Phrase>> phrases_;
};

Symbol with_spaces_for_dashes(Symbol text) {
  static SymbolMemo<Symbol> memo;
  return memo.get(text, [&](std::string_view token) {
    if (!token.contains('-')) return text;
    static const Regex dashes("-+");
    return intern(dashes.replace_all(token, " "));
  });
}

template <typename Value>
class CompoundWalk {
 public:
  CompoundWalk(const PhraseIndex<Value>& phrases, Symbol first) : walk_(phrases.start(first)), after_space_(view(first).ends_with(' ')) {}

  bool finished() const { return walk_.finished(); }
  const PhraseIndex<Value>::Phrase* phrase() const { return walk_.phrase(); }

  void advance(const Token& token) {
    if (preceded_by_whitespace(token)) append(" ");
    append(view(with_spaces_for_dashes(token.text)));
  }

 private:
  void append(std::string_view text) {
    if (after_space_ && text.starts_with(' ')) text.remove_prefix(1);
    if (text.empty()) return;
    walk_.advance(text);
    after_space_ = text.ends_with(' ');
  }

  PhraseIndex<Value>::Walk walk_;
  bool after_space_;
};

bool has_uppercase_part(std::string_view text) {
  return std::ranges::any_of(split(text, ' '), [](const std::string& part) { return part != "-" && is_all_uppercase(part); });
}

std::string with_dashes(std::string text) {
  std::ranges::replace(text, ' ', '-');
  return text;
}

}  // namespace

Compounds::Compounds(const std::filesystem::path& data, const Speller& speller)
    : phrases_(load(data / "resource/en/compounds.txt")), speller_(speller) {}

std::map<std::string, Compounds::Spelling> Compounds::load(const std::filesystem::path& path) {
  std::map<std::string, Spelling> phrases;
  for_each_entry(path, [&](std::string_view line) {
    std::string phrase(without_comment(line));
    if (phrase.empty()) return;
    std::ranges::replace(phrase, '-', ' ');
    const char marker = phrase.back();
    if (std::string_view("+*?$").contains(marker)) phrase.pop_back();
    Spelling& spelling = phrases[phrase];
    spelling.joined |= marker != '*';
    spelling.dashed |= marker != '+' && marker != '?';
    spelling.lowercase |= marker == '?' || marker == '$';
  });
  return phrases;
}

void Compounds::check(const Sentence& sentence, std::vector<Match>& matches) const {
  static const ImmunePhrases immune_phrases;
  const auto immune = immune_phrases.find(sentence);
  std::vector<const Token*> words;
  words.reserve(word_count(sentence));
  for (std::size_t i = 1; i < word_count(sentence); ++i) {
    const Token& token = word(sentence, i);
    if (!token.immunized && !immune.contains(&token)) words.push_back(&token);
  }
  if (words.empty()) return;

  std::optional<std::uint32_t> last_from;
  const Symbol opening = with_spaces_for_dashes(words.front()->text);
  CompoundWalk opening_walk(phrases_, starts_with_uppercase(view(opening)) ? intern(uncapitalize(view(opening))) : opening);
  for (std::size_t size = 1; size < longest_compound && !opening_walk.finished(); ++size) {
    if (const auto* phrase = opening_walk.phrase()) {
      if (auto match = correct(sentence, Words(words).first(size), words.front()->start, *phrase)) {
        last_from = match->from;
        matches.push_back(std::move(*match));
        break;
      }
    }
    if (size == words.size()) break;
    opening_walk.advance(*words[size]);
  }

  for (std::size_t first = 0; first < words.size(); ++first) {
    CompoundWalk walk(phrases_, with_spaces_for_dashes(words[first]->text));
    const Phrase* longest = nullptr;
    std::size_t longest_size = 0;
    for (std::size_t size = 1; !walk.finished(); ++size) {
      if (const auto* phrase = walk.phrase()) {
        longest = phrase;
        longest_size = size;
      }
      if (size == longest_compound || first + size == words.size()) break;
      walk.advance(*words[first + size]);
    }
    if (!longest) continue;
    auto match = correct(sentence, Words(words).subspan(first, longest_size), words[first]->start, *longest);
    if (match && last_from != match->from) {
      last_from = match->from;
      matches.push_back(std::move(*match));
    }
  }
}

std::optional<Match> Compounds::correct(const Sentence& sentence, Words words, std::uint32_t from, const Phrase& phrase) const {
  std::string original(view(words.front()->text));
  for (const Token* token : words.subspan(1)) {
    if (preceded_by_whitespace(*token)) original += ' ';
    original += view(token->text);
  }
  const auto to = words.back()->end;
  auto suggestions = corrections(original, phrase);
  std::erase_if(suggestions, [&](std::string& suggestion) {
    static const Regex dashes("--+");
    suggestion = dashes.replace_all(suggestion, "-");
    return suggestion == sentence.text.substr(from, to - from) || speller_.misspelled(suggestion);
  });
  if (suggestions.empty()) return std::nullopt;
  return Match{specific_id("EN_COMPOUNDS", phrase.first), sentence.offset + from, sentence.offset + to, std::move(suggestions), 2};
}

std::vector<std::string> Compounds::corrections(const std::string& original, const Phrase& phrase) const {
  const Spelling& spelling = phrase.second;
  if (spelling.dashed && !original.contains(' ')) return {};
  const auto first_part = std::string_view(phrase.first).substr(0, phrase.first.find(' '));
  if (is_single_character(first_part)) return {with_dashes(original)};
  std::vector<std::string> suggestions;
  if (spelling.dashed) suggestions.push_back(with_dashes(original));
  if (spelling.joined && !has_uppercase_part(original)) suggestions.push_back(joined(original, phrase));
  return suggestions;
}

std::string Compounds::joined(std::string_view original, const Phrase& phrase) const {
  std::string unchanged;
  std::string lowercase_middle;
  for (const auto& part : split(with_dashes(std::string(original)), '-')) {
    lowercase_middle += unchanged.empty() ? part : uncapitalize(part);
    unchanged += part;
  }
  if (lowercase_middle == unchanged) return unchanged;
  const bool lowers_middle = phrase.second.lowercase || std::ranges::any_of(phrases_.phrases(), [&](const Phrase& other) {
                               return other.second.lowercase && phrase.first.contains(other.first);
                             });
  return lowers_middle ? lowercase_middle : unchanged;
}

}  // namespace rules
