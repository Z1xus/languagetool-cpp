#include "pattern_xml.hpp"

#include <algorithm>
#include <fstream>
#include <functional>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>

namespace {

constexpr std::string_view comment_start = "<!--";
constexpr std::string_view comment_end = "-->";
constexpr std::string_view entity_start = "<!ENTITY";

struct ByContent : std::hash<std::string_view> {
  using is_transparent = void;
};

using Entities = std::unordered_map<std::string, std::string, ByContent, std::equal_to<>>;

std::string without_comments(std::string_view xml) {
  std::string kept;
  kept.reserve(xml.size());
  while (true) {
    const auto start = xml.find(comment_start);
    kept += xml.substr(0, start);
    if (start == std::string_view::npos) return kept;
    xml.remove_prefix(std::min(xml.size(), xml.find(comment_end, start) + comment_end.size()));
  }
}

class EntityExpander {
 public:
  explicit EntityExpander(std::string_view document_type) {
    for (auto start = document_type.find(entity_start); start != std::string_view::npos; start = document_type.find(entity_start, start)) {
      const auto name = document_type.find_first_not_of(" \t\r\n", start + entity_start.size());
      const auto name_end = document_type.find_first_of(" \t\r\n", name);
      const auto quote = document_type.find_first_of("\"'", name_end);
      const auto quote_end = document_type.find(document_type[quote], quote + 1);
      entities_.emplace(document_type.substr(name, name_end - name), document_type.substr(quote + 1, quote_end - quote - 1));
      start = quote_end;
    }
  }

  std::string expand(std::string_view xml) {
    result_.reserve(xml.size() * 2);
    append(xml);
    return std::move(result_);
  }

 private:
  void append(std::string_view xml) {
    const char* const special = "&<>\"'";
    while (true) {
      const auto position = xml.find_first_of(special);
      result_ += xml.substr(0, position);
      if (position == std::string_view::npos) return;
      xml.remove_prefix(position);
      const char current = xml.front();
      if (current == '&') {
        const auto end = xml.find(';');
        const auto entity = end == std::string_view::npos ? entities_.end() : entities_.find(xml.substr(1, end - 1));
        if (entity != entities_.end()) {
          ++depth_;
          append(entity->second);
          --depth_;
          xml.remove_prefix(end + 1);
          continue;
        }
      }
      const bool is_inside_attribute = depth_ > attribute_depth_ && attribute_quote_ == current;
      if (is_inside_attribute) {
        result_ += current == '"' ? "&quot;" : "&apos;";
      } else {
        track(current);
        result_ += current;
      }
      xml.remove_prefix(1);
    }
  }

  void track(char current) {
    if (attribute_quote_ != 0) {
      if (current == attribute_quote_) attribute_quote_ = 0;
    } else if (current == '<') {
      in_tag_ = true;
    } else if (current == '>') {
      in_tag_ = false;
    } else if (in_tag_ && current != '&') {
      attribute_quote_ = current;
      attribute_depth_ = depth_;
    }
  }

  Entities entities_;
  std::string result_;
  int depth_ = 0;
  int attribute_depth_ = 0;
  bool in_tag_ = false;
  char attribute_quote_ = 0;
};

}  // namespace

std::unique_ptr<pugi::xml_document> load_xml_with_entities(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) throw std::runtime_error("cannot open " + path.string());
  const auto xml = without_comments(std::string(std::istreambuf_iterator<char>(file), {}));
  const auto root = std::min(xml.find("<rules"), xml.size());
  const auto expanded = EntityExpander(std::string_view(xml).substr(0, root)).expand(std::string_view(xml).substr(root));

  auto document = std::make_unique<pugi::xml_document>();
  const auto result =
      document->load_buffer(expanded.data(), expanded.size(), pugi::parse_default | pugi::parse_ws_pcdata, pugi::encoding_utf8);
  if (!result) throw std::runtime_error(path.string() + ": " + result.description());
  return document;
}
