#include "pattern_loader.hpp"

#include <algorithm>
#include <stdexcept>
#include <string_view>

#include "pattern_priority.hpp"
#include "pattern_xml.hpp"

namespace {

constexpr std::string_view suggestion_start = "<suggestion>";
constexpr std::string_view suggestion_end = "</suggestion>";
constexpr std::string_view spelling_check_mark = "<pleasespellme/>";
constexpr char match_element_mark = '\x01';

bool is_yes(pugi::xml_node node, const char* attribute) { return std::string_view(node.attribute(attribute).value()) == "yes"; }

std::optional<std::string> optional_text(pugi::xml_node node, const char* attribute) {
  if (const auto found = node.attribute(attribute)) return found.value();
  return std::nullopt;
}

bool is_text(pugi::xml_node node) { return node.type() == pugi::node_pcdata || node.type() == pugi::node_cdata; }

std::string direct_text(pugi::xml_node node) {
  std::string text;
  for (const auto child : node.children()) {
    if (is_text(child)) text += child.value();
  }
  return text;
}

std::string_view trimmed(std::string_view text) {
  while (!text.empty() && static_cast<unsigned char>(text.front()) <= ' ') text.remove_prefix(1);
  while (!text.empty() && static_cast<unsigned char>(text.back()) <= ' ') text.remove_suffix(1);
  return text;
}

bool requires_case(std::string_view text) { return text.contains("\\p{Lu}") || text.contains("\\p{Ll}"); }

Regex::Case case_mode(bool sensitive) { return sensitive ? Regex::Case::sensitive : Regex::Case::insensitive; }

TokenReference::CaseConversion case_conversion(std::string_view name) {
  using enum TokenReference::CaseConversion;
  if (name.empty() || name == "none") return none;
  if (name == "startlower") return startlower;
  if (name == "startupper") return startupper;
  if (name == "allupper") return allupper;
  if (name == "alllower") return alllower;
  if (name == "preserve") return preserve;
  if (name == "firstupper") return firstupper;
  throw std::runtime_error("unknown case conversion " + std::string(name));
}

TokenReference::Skipped skipped_range(std::string_view name) {
  using enum TokenReference::Skipped;
  if (name.empty() || name == "none") return none;
  if (name == "following") return following;
  if (name == "all") return all;
  throw std::runtime_error("unknown skipped range " + std::string(name));
}

TokenReference read_reference(pugi::xml_node node) {
  TokenReference reference;
  reference.tag = optional_text(node, "postag");
  reference.tag_replacement = optional_text(node, "postag_replace");
  const auto lemma = direct_text(node);
  if (!lemma.empty()) reference.static_lemma = intern(lemma);
  if (reference.tag && (is_yes(node, "postag_regexp") || !lemma.empty())) reference.tag_regex = std::make_shared<Regex>(*reference.tag);
  if (const auto pattern = optional_text(node, "regexp_match")) reference.text_regex = std::make_shared<Regex>(*pattern);
  reference.text_replacement = optional_text(node, "regexp_replace");
  reference.conversion = case_conversion(node.attribute("case_conversion").value());
  reference.skipped = skipped_range(node.attribute("include_skipped").value());
  reference.token = node.attribute("no").as_int();
  return reference;
}

std::optional<FilterUse> read_filter(pugi::xml_node rule) {
  const auto node = rule.child("filter");
  if (!node) return std::nullopt;
  FilterUse filter{node.attribute("class").value(), {}};
  std::string_view rest = trimmed(node.attribute("args").value());
  while (!rest.empty()) {
    const auto end = std::min(rest.find_first_of(" \t\r\n"), rest.size());
    const auto argument = rest.substr(0, end);
    const auto colon = argument.find(':');
    if (colon == std::string_view::npos) throw std::runtime_error("invalid filter argument " + std::string(argument));
    filter.arguments.emplace_back(argument.substr(0, colon), argument.substr(colon + 1));
    rest = trimmed(rest.substr(end));
  }
  return filter;
}

struct MarkerSpan {
  int start = -1;
  int end = -1;
  bool found() const { return start != -1 && end != -1; }
};

void set_elements(TokenPattern& pattern, std::vector<PatternElement> elements) {
  pattern.elements = std::move(elements);
  pattern.optional_count = static_cast<int>(std::ranges::count(pattern.elements, 0, &PatternElement::minimum));
  pattern.starts_sentence = !pattern.elements.empty() && pattern.elements.front().sentence_start;
  pattern.longest = 0;
  for (const auto& element : pattern.elements) {
    if (element.maximum == unlimited || element.skip == unlimited) {
      pattern.longest = unlimited;
      return;
    }
    pattern.longest += element.maximum + element.skip;
  }
}

class TokenReader {
 public:
  explicit TokenReader(PatternTests& tests) : tests_(tests) {}

  TokenPattern read(pugi::xml_node node, bool case_sensitive, MarkerSpan& marker) {
    elements_.clear();
    element_tags_.clear();
    case_sensitive_ = case_sensitive;
    tokens_ = 0;
    marker_tokens_ = 0;
    read_children(node, marker);
    TokenPattern pattern;
    set_elements(pattern, std::move(elements_));
    if (marker.found()) {
      pattern.start_correction = marker.start;
      pattern.end_correction = marker.end - marker_tokens_;
    }
    return pattern;
  }

  const std::vector<pugi::xml_attribute>& element_tags() const { return element_tags_; }

 private:
  enum class Group { none, all_of, any_of };

  void read_children(pugi::xml_node node, MarkerSpan& marker) {
    for (const auto child : node.children()) {
      const std::string_view name = child.name();
      if (name == "token") {
        ++tokens_;
        ++marker_tokens_;
        read_token(child, Group::none, 0);
      } else if (name == "and" || name == "or") {
        ++marker_tokens_;
        int position = 0;
        for (const auto token : child.children("token")) read_token(token, name == "and" ? Group::all_of : Group::any_of, position++);
        ++tokens_;
      } else if (name == "marker") {
        marker.start = tokens_;
        in_marker_ = true;
        read_children(child, marker);
        in_marker_ = false;
        marker.end = marker_tokens_;
      } else if (name == "unify") {
        in_unification_ = true;
        read_children(child, marker);
        in_unification_ = false;
      } else if (name == "example") {
        read_children(child, marker);
      } else if (!name.empty() && name != "feature") {
        throw std::runtime_error("unknown pattern element " + std::string(name));
      }
    }
  }

  ReadingTest reading_test(pugi::xml_node node, std::string_view text, bool case_sensitive) {
    ReadingTest test;
    const auto syntax = is_yes(node, "regexp") && !node.child("match") ? SymbolTests::Syntax::regex : SymbolTests::Syntax::literal;
    test.has_text = !text.empty();
    if (test.has_text) test.text = tests_.words.add(text, syntax, case_mode(case_sensitive));
    test.inflected = is_yes(node, "inflected");
    test.negated = is_yes(node, "negate");
    if (const auto tag = node.attribute("postag")) {
      test.has_tag = true;
      test.tag = is_yes(node, "postag_regexp") ? tests_.tags.add(trimmed(tag.value()), SymbolTests::Syntax::regex, Regex::Case::sensitive)
                                               : tests_.tags.add(tag.value(), SymbolTests::Syntax::literal, Regex::Case::sensitive);
      test.tag_negated = is_yes(node, "negate_pos");
    }
    const std::string_view spacing = node.attribute("spacebefore").value();
    if (spacing == "yes") test.spacing = ReadingTest::Spacing::required;
    if (!spacing.empty() && spacing != "yes" && spacing != "ignore") test.spacing = ReadingTest::Spacing::forbidden;
    return test;
  }

  void read_exceptions(pugi::xml_node token, bool token_case, PatternElement& element) {
    for (const auto node : token.children("exception")) {
      const auto text = direct_text(node);
      const bool previous = std::string_view(node.attribute("scope").value()) == "previous";
      if (!text.empty() || node.attribute("postag")) {
        const auto explicit_case = node.attribute("case_sensitive");
        const bool sensitive = requires_case(text) || (explicit_case ? is_yes(node, "case_sensitive") : token_case);
        auto test = reading_test(node, trimmed(text), sensitive);
        test.spacing = ReadingTest::Spacing::any;
        if (previous) {
          element.previous_exceptions.push_back(test);
        } else {
          element.exceptions.push_back({test, std::string_view(node.attribute("scope").value()) == "next"});
        }
      }
      const auto spacing = reading_test(node, {}, false).spacing;
      if (spacing == ReadingTest::Spacing::any) continue;
      if (!element.previous_exceptions.empty()) {
        element.previous_exceptions.back().spacing = spacing;
      } else if (!element.exceptions.empty()) {
        element.exceptions.back().reading.spacing = spacing;
      }
    }
  }

  void read_text(pugi::xml_node node, bool token_case, PatternElement& element) {
    std::string text;
    std::optional<TokenReference> reference;
    for (const auto child : node.children()) {
      if (is_text(child)) text += child.value();
      if (std::string_view(child.name()) == "match") {
        reference = read_reference(child);
        text += '\\' + std::to_string(reference->token);
      }
    }
    const auto pattern = trimmed(text);
    const bool case_from_pattern = !node.attribute("case_sensitive") || node.child("exception");
    const bool sensitive = token_case || (case_from_pattern && requires_case(pattern));
    element.reading = reading_test(node, pattern, sensitive);
    if (reference) element.referenced = std::make_shared<ReferencedText>(std::move(*reference), std::string(pattern), case_mode(sensitive));
  }

  void read_token(pugi::xml_node node, Group group, int position) {
    const auto explicit_case = node.attribute("case_sensitive");
    const bool token_case = explicit_case ? is_yes(node, "case_sensitive") : case_sensitive_;

    PatternElement element;
    read_text(node, token_case, element);
    read_exceptions(node, token_case, element);
    element.skip = node.attribute("skip").as_int();
    element.maximum = node.attribute("max").as_int(1);
    minimum_ = node.attribute("min").as_int(minimum_);
    element.minimum = minimum_ == 0 ? 0 : 1;
    if (const auto chunk = node.attribute("chunk")) {
      element.chunk = tests_.chunks.add(chunk.value(), SymbolTests::Syntax::literal, Regex::Case::sensitive);
    } else if (const auto chunk_regex = node.attribute("chunk_re")) {
      element.chunk = tests_.chunks.add(chunk_regex.value(), SymbolTests::Syntax::regex, Regex::Case::sensitive);
    }
    element.inside_marker = in_marker_;
    element.unified = in_unification_;
    element.sentence_start = std::string_view(node.attribute("postag").value()) == "SENT_START" && !element.reading.tag_negated;

    if (group == Group::all_of && position > 0) {
      elements_.back().all_of.push_back(std::move(element));
    } else if (group == Group::any_of && position > 0) {
      elements_.back().any_of.push_back(std::move(element));
    } else {
      const auto copies = static_cast<std::size_t>(std::max(minimum_, 1));
      elements_.insert(elements_.end(), copies, element);
      element_tags_.insert(element_tags_.end(), copies, node.attribute("postag"));
      minimum_ = 1;
    }
  }

  PatternTests& tests_;
  std::vector<PatternElement> elements_;
  std::vector<pugi::xml_attribute> element_tags_;
  int tokens_ = 0;
  int marker_tokens_ = 0;
  int minimum_ = 1;
  bool case_sensitive_ = false;
  bool in_marker_ = false;
  bool in_unification_ = false;
};

struct Classification {
  std::string id;
  std::string issue_type;
  bool enabled = true;

  Classification refined(pugi::xml_node node) const {
    Classification inner = *this;
    if (const auto own_id = node.attribute("id")) inner.id = own_id.value();
    if (const auto own_type = node.attribute("type")) inner.issue_type = own_type.value();
    const std::string_view by_default = node.attribute("default").value();
    const std::string tags = " " + std::string(node.attribute("tags").value()) + " ";
    const bool picky = tags.contains(" picky ");
    inner.enabled = enabled && by_default != "off" && by_default != "temp_off" && !picky;
    return inner;
  }
};

class GrammarLoader {
 public:
  explicit GrammarLoader(PatternTests& tests) : reader_(tests) {}

  void load(const std::filesystem::path& path) {
    const auto document = load_xml_with_entities(path);
    for (const auto category : document->child("rules").children("category")) {
      category_id_ = category.attribute("id").value();
      const auto classification = Classification{}.refined(category);
      if (!classification.enabled) continue;
      for (const auto node : category.children()) {
        const std::string_view name = node.name();
        group_antipatterns_.clear();
        if (name == "rule") load_rule(node, {}, 1, classification);
        if (name == "rulegroup") load_group(node, classification);
      }
    }
  }

  std::vector<GrammarRule> take() { return std::move(rules_); }

 private:
  using References = std::shared_ptr<std::vector<TokenReference>>;

  void load_group(pugi::xml_node group, const Classification& category) {
    const auto classification = category.refined(group);
    if (!classification.enabled) return;
    int position = 0;
    for (const auto node : group.children()) {
      const std::string_view name = node.name();
      if (name == "antipattern") group_antipatterns_.push_back(read_antipattern(node));
      if (name == "rule") load_rule(node, group, ++position, classification);
    }
  }

  std::shared_ptr<const TokenPattern> read_antipattern(pugi::xml_node node) {
    MarkerSpan marker;
    auto pattern = reader_.read(node, is_yes(node, "case_sensitive"), marker);
    if (!marker.found()) {
      for (auto& element : pattern.elements) element.inside_marker = true;
    }
    return std::make_shared<TokenPattern>(std::move(pattern));
  }

  void load_rule(pugi::xml_node node, pugi::xml_node group, int position, const Classification& outer) {
    const auto classification = outer.refined(node);
    if (!classification.enabled) return;

    GrammarRule rule;
    rule.id = classification.id;
    rule.full_id = rule.id + "[" + std::to_string(position) + "]";
    rule.priority = pattern_priority(rule.id, category_id_, classification.issue_type == "style");
    rule.minimum_previous_matches = node.attribute("min_prev_matches").as_int(group.attribute("min_prev_matches").as_int());
    rule.distance_tokens = node.attribute("distance_tokens").as_int(group.attribute("distance_tokens").as_int());
    rule.filter = read_filter(node);
    rule.antipatterns = group_antipatterns_;
    for (const auto antipattern : node.children("antipattern")) rule.antipatterns.push_back(read_antipattern(antipattern));

    read_texts(node, rule);
    if (const auto regexp = node.child("regexp")) {
      rule.regex = read_regex(regexp);
      rules_.push_back(std::move(rule));
      return;
    }

    const auto pattern = node.child("pattern");
    MarkerSpan marker;
    rule.uses_raw_tags = is_yes(pattern, "raw_pos");
    rule.pattern = reader_.read(pattern, is_yes(pattern, "case_sensitive"), marker);
    message_references_ = std::make_shared<std::vector<TokenReference>>(std::move(rule.message.references));
    suggestion_references_ = std::make_shared<std::vector<TokenReference>>(std::move(rule.suggestions.references));
    const auto elements = std::move(rule.pattern.elements);
    add_variants(rule, elements, {});
  }

  void add_variants(const GrammarRule& rule, const std::vector<PatternElement>& elements, std::vector<PatternElement> chosen) {
    if (chosen.size() == elements.size()) {
      auto& added = rules_.emplace_back(rule);
      set_elements(added.pattern, std::move(chosen));
      added.message.references = std::exchange(*message_references_, {});
      added.suggestions.references = std::exchange(*suggestion_references_, {});
      return;
    }
    auto element = elements[chosen.size()];
    const auto alternatives = std::exchange(element.any_of, {});
    const auto message_backup = std::make_shared<std::vector<TokenReference>>(*message_references_);
    const auto suggestion_backup = std::make_shared<std::vector<TokenReference>>(*suggestion_references_);
    for (const auto& alternative : alternatives) {
      auto variant = chosen;
      variant.push_back(alternative);
      add_variants(rule, elements, std::move(variant));
      message_references_ = message_backup;
      suggestion_references_ = suggestion_backup;
    }
    chosen.push_back(std::move(element));
    add_variants(rule, elements, std::move(chosen));
  }

  static RegexPattern read_regex(pugi::xml_node node) {
    const auto text = direct_text(node);
    std::string pattern;
    const bool exact = std::string_view(node.attribute("type").value()) == "exact";
    bool in_brackets = false;
    for (const char current : text) {
      if (current == '[') in_brackets = true;
      if (current == ']') in_brackets = false;
      if (current == ' ' && !in_brackets && !exact) {
        pattern += "(?:[\\s\u00A0\u202F]+)";
      } else {
        pattern += current;
      }
    }
    return {std::make_shared<Regex>(pattern, case_mode(is_yes(node, "case_sensitive"))), node.attribute("mark").as_uint()};
  }

  static void append_content(pugi::xml_node node, bool in_suggestion, bool suppressed, SuggestionText& output) {
    for (const auto child : node.children()) {
      const std::string_view name = child.name();
      if (is_text(child)) {
        output.text += child.value();
      } else if (name == "suggestion") {
        append_suggestion(child, suppressed, output);
      } else if (name == "match") {
        auto& reference = output.references.emplace_back(read_reference(child));
        reference.message_only = !in_suggestion;
        reference.suppress_misspelled = in_suggestion && suppressed;
        output.text += match_element_mark;
        output.text += '\\' + std::to_string(reference.token);
      }
    }
  }

  static void append_suggestion(pugi::xml_node node, bool rule_suppressed, SuggestionText& output) {
    const bool suppressed = rule_suppressed || is_yes(node, "suppress_misspelled");
    output.text += suggestion_start;
    if (suppressed) output.text += spelling_check_mark;
    append_content(node, true, suppressed, output);
    output.text += suggestion_end;
  }

  static void add_plain_references(SuggestionText& output) {
    std::vector<TokenReference> references;
    std::string text;
    std::size_t next = 0;
    for (std::size_t i = 0; i < output.text.size(); ++i) {
      const char current = output.text[i];
      const bool is_reference = current == '\\' && i + 1 < output.text.size() && output.text[i + 1] >= '0' && output.text[i + 1] <= '9';
      if (is_reference && i > 0 && output.text[i - 1] == match_element_mark) {
        references.push_back(output.references[next++]);
      } else if (is_reference) {
        references.emplace_back().message_only = true;
      }
      if (current != match_element_mark) text += current;
    }
    output = {std::move(text), std::move(references)};
  }

  static void read_texts(pugi::xml_node node, GrammarRule& rule) {
    bool rule_suppressed = false;
    for (const auto child : node.children()) {
      const std::string_view name = child.name();
      if (name == "message") {
        rule_suppressed = is_yes(child, "suppress_misspelled");
        if (rule_suppressed) rule.message.text += spelling_check_mark;
        append_content(child, false, rule_suppressed, rule.message);
      } else if (name == "suggestion") {
        append_suggestion(child, rule_suppressed, rule.suggestions);
      }
    }
    add_plain_references(rule.message);
    add_plain_references(rule.suggestions);
  }

  TokenReader reader_;
  std::string category_id_;
  std::vector<std::shared_ptr<const TokenPattern>> group_antipatterns_;
  References message_references_;
  References suggestion_references_;
  std::vector<GrammarRule> rules_;
};

class DisambiguationLoader {
 public:
  explicit DisambiguationLoader(PatternTests& tests) : tests_(tests), reader_(tests) {}

  void load(const std::filesystem::path& path) {
    const auto document = load_xml_with_entities(path);
    group_antipatterns_.clear();
    marker_ = {};
    for (const auto node : document->child("rules").children()) {
      const std::string_view name = node.name();
      if (name == "rule") load_rule(node, node.attribute("id").value(), 1);
      if (name == "rulegroup") load_group(node);
      if (name == "unification") load_agreement(node);
    }
  }

  DisambiguationRules take() { return std::move(loaded_); }

 private:
  void load_agreement(pugi::xml_node node) {
    for (const auto equivalence : node.children("equivalence")) {
      const auto token = equivalence.child("token");
      loaded_.agreement_tests.push_back(
          tests_.tags.add(token.attribute("postag").value(), SymbolTests::Syntax::regex, Regex::Case::sensitive));
    }
  }

  void load_group(pugi::xml_node group) {
    group_antipatterns_.clear();
    int position = 0;
    for (const auto node : group.children()) {
      const std::string_view name = node.name();
      if (name == "antipattern") group_antipatterns_.push_back(read_antipattern(node));
      if (name == "rule") load_rule(node, node.attribute("id").as_string(group.attribute("id").value()), ++position);
    }
  }

  std::shared_ptr<const TokenPattern> read_antipattern(pugi::xml_node node) {
    case_sensitive_ = is_yes(node, "case_sensitive");
    return std::make_shared<TokenPattern>(reader_.read(node, case_sensitive_, marker_));
  }

  static DisambiguationRule::Action action(std::string_view name) {
    using enum DisambiguationRule::Action;
    if (name.empty() || name == "replace") return replace;
    if (name == "add") return add;
    if (name == "filter") return filter;
    if (name == "filterall") return filterall;
    if (name == "ignore_spelling") return ignore_spelling;
    if (name == "remove") return remove;
    if (name == "unify") return unify;
    throw std::runtime_error("unknown disambiguation action " + std::string(name));
  }

  void load_rule(pugi::xml_node node, std::string_view id, int position) {
    DisambiguationRule rule;
    rule.full_id = std::string(id) + "[" + std::to_string(position) + "]";
    rule.filter = read_filter(node);
    rule.antipatterns = group_antipatterns_;
    for (const auto child : node.children()) {
      const std::string_view name = child.name();
      if (name == "antipattern") {
        rule.antipatterns.push_back(read_antipattern(child));
      } else if (name == "pattern") {
        case_sensitive_ = case_sensitive_ || is_yes(child, "case_sensitive");
        rule.pattern = reader_.read(child, case_sensitive_, marker_);
        for (const auto tag : reader_.element_tags()) rule.element_choices.push_back(tag_choice(tag));
      } else if (name == "disambig") {
        read_action(child, rule);
      }
    }
    case_sensitive_ = false;
    marker_ = {};
    if (rule.action != DisambiguationRule::Action::filterall) rule.element_choices.clear();
    loaded_.rules.push_back(std::move(rule));
  }

  static TagChoice tag_choice(pugi::xml_attribute tag) {
    if (!tag) return {};
    return {intern(tag.value()), std::make_shared<Regex>(tag.value())};
  }

  static void read_action(pugi::xml_node node, DisambiguationRule& rule) {
    rule.action = action(node.attribute("action").value());
    const auto match = node.child("match");
    if (match) rule.action = DisambiguationRule::Action::select;
    rule.choice = tag_choice((match ? match : node).attribute("postag"));
    for (const auto word : node.children("wd")) {
      const auto lemma = word.attribute("lemma");
      const auto tag = word.attribute("pos");
      const auto text = direct_text(word);
      rule.new_readings.push_back({text.empty() ? Symbol::none : intern(text),
                                   {lemma ? intern(lemma.value()) : Symbol::none, tag ? intern(tag.value()) : Symbol::none}});
    }
  }

  PatternTests& tests_;
  TokenReader reader_;
  MarkerSpan marker_;
  bool case_sensitive_ = false;
  std::vector<std::shared_ptr<const TokenPattern>> group_antipatterns_;
  DisambiguationRules loaded_;
};

void finish(PatternTests& tests) {
  tests.words.finish();
  tests.tags.finish();
  tests.chunks.finish();
}

}  // namespace

std::vector<GrammarRule> load_grammar(const std::filesystem::path& data, PatternTests& tests) {
  GrammarLoader loader(tests);
  const auto directory = data / "rules" / "en";
  for (const auto* file : {"grammar.xml", "style.xml", "en-US/grammar.xml", "en-US/style.xml"}) loader.load(directory / file);
  finish(tests);
  return loader.take();
}

DisambiguationRules load_disambiguation(const std::filesystem::path& data, PatternTests& tests) {
  DisambiguationLoader loader(tests);
  loader.load(data / "resource" / "en" / "disambiguation.xml");
  loader.load(data / "resource" / "disambiguation-global.xml");
  finish(tests);
  return loader.take();
}
