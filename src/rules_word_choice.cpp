#include "rules_word_choice.hpp"

#include <algorithm>

#include "folding.hpp"
#include "unicode.hpp"

namespace rules {

namespace {

bool separates_article(Symbol text) {
  static SymbolMemo<bool> memo;
  return memo.get(text, [](std::string_view token) {
    static const Regex separator("[-\"“'‘()\\[\\]]+");
    return separator.matches(token);
  });
}

std::string with_case_of(std::string_view model, const std::string& text) {
  if (is_capitalized(model)) return uppercase_first(lowercase(text));
  return is_all_uppercase(model) ? uppercase(text) : text;
}

std::uint32_t java_hash_set_bucket(const Reading& reading) {
  if (reading.lemma == Symbol::none) return 0;
  std::uint32_t hash = 0;
  for (const char16_t unit : to_utf16(view(reading.lemma))) hash = hash * 31 + unit;
  return (hash ^ (hash >> 16)) % 16;
}

std::vector<Reading> in_java_hash_set_order(std::vector<Reading> readings) {
  std::ranges::stable_sort(readings, {}, java_hash_set_bucket);
  return readings;
}

std::string bounded(const std::string& pattern) { return "\\b(" + pattern + ")\\b"; }

}  // namespace

void ArticleAgreement::check(const Sentence& sentence, std::vector<Match>& matches) const {
  static const Symbol a = intern("a");
  static const Symbol an = intern("an");
  static const Symbol determiner_tag = intern("DT");
  std::size_t determiner = 0;
  for (std::size_t i = 1; i < word_count(sentence); ++i) {
    const Token& token = word(sentence, i);
    if (determiner > 0) {
      const Token& article = word(sentence, determiner);
      const Symbol used = determiner == 1 ? lowercased(article.text) : article.text;
      if (used == a || used == an) {
        const auto expected = expected_.get(token.text, [&](std::string_view text) { return articles_.article_for(text, true); });
        if (expected == (used == a ? IndefiniteArticle::an : IndefiniteArticle::a)) {
          const std::string_view replacement = used == a ? "an" : "a";
          matches.push_back({"EN_A_VS_AN",
                             sentence.offset + article.start,
                             sentence.offset + article.end,
                             {starts_with_uppercase(view(article.text)) ? uppercase_first(replacement) : std::string(replacement)},
                             -1});
        }
      }
    }
    if (has_tag(token, determiner_tag)) {
      determiner = i;
    } else if (determiner > 0) {
      const bool continues = i + 1 < word_count(sentence) && utf16_length(view(word(sentence, i + 1).text)) > 1;
      if (!continues || !separates_article(token.text)) determiner = 0;
    }
  }
}

ConfusedWords::ConfusedWords(const std::filesystem::path& data) {
  std::string all_words;
  for_each_entry(data / "rules/en/wrongWordInContext.txt", [&](std::string_view line) {
    const auto columns = split(line, '\t');
    if (columns.size() < 6) return;
    pairs_.push_back({Side{Regex(bounded(columns[0])), columns[2], Regex(bounded(columns[4]))},
                      Side{Regex(bounded(columns[1])), columns[3], Regex(bounded(columns[5]))}});
    all_words += (all_words.empty() ? "" : "|") + columns[0] + "|" + columns[1];
  });
  any_word_.emplace(bounded(all_words));
}

ConfusedWords::WordSet ConfusedWords::confused_words_in(std::string_view token) const {
  WordSet words = 0;
  if (!any_word_->find(token)) return words;
  for (std::size_t pair = 0; pair < pairs_.size(); ++pair) {
    for (std::size_t side = 0; side < 2; ++side) {
      if (pairs_[pair][side].word.find(token)) words |= WordSet{1} << (2 * pair + side);
    }
  }
  return words;
}

void ConfusedWords::check(const Sentence& sentence, std::vector<Match>& matches) const {
  const auto words_in = [&](const Token& token) {
    const auto words = word_sets_.get(token.text, [&](std::string_view text) { return confused_words_in(text); });
    return words != 0 && !has_tag_containing(token, "IS_URL") ? words : WordSet{0};
  };
  WordSet found = 0;
  for (std::size_t i = 1; i < word_count(sentence); ++i) found |= words_in(word(sentence, i));
  if (found == 0) return;

  const auto mentions = [&](const Regex& context) {
    for (std::size_t i = 1; i < word_count(sentence); ++i) {
      if (context.find(view(word(sentence, i).text))) return true;
    }
    return false;
  };
  for (std::size_t pair = 0; pair < pairs_.size(); ++pair) {
    const auto sides = found >> (2 * pair) & 3;
    if (sides != 1 && sides != 2) continue;
    const Side& used = pairs_[pair][sides - 1];
    const Side& other = pairs_[pair][2 - sides];
    if (!mentions(other.context) || mentions(used.context)) continue;
    std::size_t i = 1;
    while ((words_in(word(sentence, i)) >> (2 * pair) & sides) == 0) ++i;
    const Token& token = word(sentence, i);
    const auto text = view(token.text);
    const auto replacement = with_case_of(text, replace_first_ignoring_case(text, used.differing_part, other.differing_part));
    matches.push_back({specific_id("ENGLISH_WRONG_WORD_IN_CONTEXT", std::string(text) + "_" + replacement),
                       sentence.offset + token.start,
                       sentence.offset + token.end,
                       {replacement},
                       0});
  }
}

SpellingCoherency::SpellingCoherency(const std::filesystem::path& data) {
  for_each_entry(data / "rules/en/coherency.txt", [&](std::string_view line) {
    const auto spellings = split(line, ';');
    if (spellings.size() != 2) return;
    const Symbol first = intern(spellings[0]);
    const Symbol second = intern(spellings[1]);
    variants_[first].push_back(second);
    variants_[second].push_back(first);
  });
}

void SpellingCoherency::check(const Document& document, std::vector<Match>& matches) const {
  std::unordered_map<Symbol, Symbol> spelling_in_use;
  const auto conflicts = [&](const Sentence& sentence, const Token& token, Symbol lemma) {
    const auto variants = variants_.find(lemma);
    if (variants == variants_.end()) return false;
    const auto in_use = spelling_in_use.find(lemma);
    if (in_use == spelling_in_use.end()) {
      for (const Symbol variant : variants->second) spelling_in_use.insert_or_assign(variant, lemma);
      return false;
    }
    const auto text = view(token.text);
    auto replacement = replace_first_ignoring_case(text, view(lemma), view(in_use->second));
    if (starts_with_uppercase(text)) replacement = uppercase_first(replacement);
    if (lowercase(replacement) != lowercase(text)) {
      matches.push_back({"EN_WORD_COHERENCY", sentence.offset + token.start, sentence.offset + token.end, {replacement}, 0});
    }
    return true;
  };

  for (const Sentence& sentence : document.sentences) {
    for (std::size_t i = 1; i < word_count(sentence); ++i) {
      const Token& token = word(sentence, i);
      const auto lemma_of = [&](const Reading& reading) { return reading.lemma == Symbol::none ? token.text : reading.lemma; };
      if (std::ranges::none_of(token.readings, [&](const Reading& reading) { return variants_.contains(lemma_of(reading)); })) continue;
      Symbol lemma = token.text;
      for (const Reading& reading : in_java_hash_set_order(token.readings)) {
        if (reading.lemma != Symbol::none) lemma = reading.lemma;
        if (conflicts(sentence, token, lemma)) break;
      }
    }
  }
}

}  // namespace rules
