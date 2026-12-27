#include "folding.hpp"

#include <array>

#include "unicode.hpp"

namespace {

constexpr std::u16string_view accented_letters =
    u"AÀÁÂÃÄÅĀĂĄǍǞǠǺȀȂȦḀẠẢẤẦẨẪẬẮẰẲẴẶ CÇĆĈĊČḈ EÈÉÊËĒĔĖĘĚȄȆȨḔḖḘḚḜẸẺẼẾỀỂỄỆ IÌÍÎÏĨĪĬĮİǏȈȊḬḮỈỊ NÑŃŅŇǸṄṆṈṊ "
    u"OÒÓÔÕÖŌŎŐƠǑǪǬȌȎȪȬȮȰṌṎṐṒỌỎỐỒỔỖỘỚỜỞỠỢ UÙÚÛÜŨŪŬŮŰŲƯǓǕǗǙǛȔȖṲṴṶṸṺỤỦỨỪỬỮỰ YÝŶŸȲẎỲỴỶỸ aàáâãäåāăąǎǟǡǻȁȃȧḁạảấầẩẫậắằẳẵặ "
    u"cçćĉċčḉ eèéêëēĕėęěȅȇȩḕḗḙḛḝẹẻẽếềểễệ iìíîïĩīĭįǐȉȋḭḯỉị nñńņňǹṅṇṉṋ oòóôõöōŏőơǒǫǭȍȏȫȭȯȱṍṏṑṓọỏốồổỗộớờởỡợ "
    u"uùúûüũūŭůűųưǔǖǘǚǜȕȗṳṵṷṹṻụủứừửữự yýÿŷȳẏẙỳỵỷỹ DĎḊḌḎḐḒ dďḋḍḏḑḓ GĜĞĠĢǦǴḠ gĝğġģǧǵḡ HĤȞḢḤḦḨḪ hĥȟḣḥḧḩḫẖ JĴ jĵǰ KĶǨḰḲḴ "
    u"kķǩḱḳḵ LĹĻĽḶḸḺḼ lĺļľḷḹḻḽ RŔŖŘȐȒṘṚṜṞ rŕŗřȑȓṙṛṝṟ SŚŜŞŠȘṠṢṤṦṨ sśŝşšșṡṣṥṧṩ TŢŤȚṪṬṮṰ tţťțṫṭṯṱẗ WŴẀẂẄẆẈ wŵẁẃẅẇẉẘ "
    u"ZŹŻŽẐẒẔ zźżžẑẓẕ ÆǢǼ æǣǽ ƷǮ ʒǯ ØǾ øǿ ¨΅῁῭΅ ΑΆἈἉἊἋἌἍἎἏᾈᾉᾊᾋᾌᾍᾎᾏᾸᾹᾺΆᾼ ΕΈἘἙἚἛἜἝῈΈ ΗΉἨἩἪἫἬἭἮἯᾘᾙᾚᾛᾜᾝᾞᾟῊΉῌ "
    u"ΙΊΪἸἹἺἻἼἽἾἿῘῙῚΊ ΟΌὈὉὊὋὌὍῸΌ ΥΎΫὙὛὝὟῨῩῪΎ ΩΏὨὩὪὫὬὭὮὯᾨᾩᾪᾫᾬᾭᾮᾯῺΏῼ ιΐίϊἰἱἲἳἴἵἶἷὶίῐῑῒΐῖῗ αάἀἁἂἃἄἅἆἇὰάᾀᾁᾂᾃᾄᾅᾆᾇᾰᾱᾲᾳᾴᾶᾷ "
    u"εέἐἑἒἓἔἕὲέ ηήἠἡἢἣἤἥἦἧὴήᾐᾑᾒᾓᾔᾕᾖᾗῂῃῄῆῇ υΰϋύὐὑὒὓὔὕὖὗὺύῠῡῢΰῦῧ οόὀὁὂὃὄὅὸό ωώὠὡὢὣὤὥὦὧὼώᾠᾡᾢᾣᾤᾥᾦᾧῲῳῴῶῷ ϒϓϔ ЕЀЁӖ ГЃ ІЇ "
    u"КЌ ИЍЙӢӤ УЎӮӰӲ ийѝӣӥ еѐёӗ гѓ ії кќ уўӯӱӳ ѴѶ ѵѷ ЖӁӜ жӂӝ АӐӒ аӑӓ ӘӚ әӛ ЗӞ зӟ ОӦ оӧ ӨӪ өӫ ЭӬ эӭ ЧӴ чӵ ЫӸ ыӹ BḂḄḆ "
    u"bḃḅḇ FḞ fḟ MḾṀṂ mḿṁṃ PṔṖ pṕṗ VṼṾ vṽṿ XẊẌ xẋẍ ſẛ ᾿῍῎῏ ῾῝῞῟ ρῤῥ ΡῬ ";

constexpr char32_t replacement_character = 0xFFFD;
constexpr std::size_t folded_units = 0x2000;
using UnitTable = std::array<char16_t, folded_units>;

constexpr UnitTable base_letters = [] {
  UnitTable table{};
  for (std::size_t unit = 0; unit < table.size(); ++unit) table[unit] = static_cast<char16_t>(unit);
  char16_t base = 0;
  for (const char16_t unit : accented_letters) {
    if (unit == u' ') {
      base = 0;
    } else if (base == 0) {
      base = unit;
    } else {
      table[unit] = base;
    }
  }
  return table;
}();

char16_t base_letter(char16_t unit) { return unit < folded_units ? base_letters[unit] : unit; }
bool is_high_surrogate(char16_t unit) { return unit >= 0xD800 && unit <= 0xDBFF; }
bool is_low_surrogate(char16_t unit) { return unit >= 0xDC00 && unit <= 0xDFFF; }
bool is_combining_mark(char16_t unit) { return unit >= 0x300 && unit <= 0x36F; }

}  // namespace

std::u16string to_utf16(std::string_view text) {
  std::u16string units;
  units.reserve(text.size());
  for (std::size_t position = 0; position < text.size();) {
    const auto lead = static_cast<unsigned char>(text[position++]);
    const int trailing = lead >= 0xF0 ? 3 : lead >= 0xE0 ? 2 : lead >= 0xC0 ? 1 : 0;
    char32_t code_point = trailing == 0 ? lead : lead & (0x3F >> trailing);
    for (int i = 0; i < trailing && position < text.size(); ++i)
      code_point = code_point << 6 | (static_cast<unsigned char>(text[position++]) & 0x3F);
    if (code_point >= 0x10000) {
      units += static_cast<char16_t>(0xD7C0 + (code_point >> 10));
      units += static_cast<char16_t>(0xDC00 | (code_point & 0x3FF));
    } else {
      units += static_cast<char16_t>(code_point);
    }
  }
  return units;
}

std::string to_utf8(std::u16string_view text) {
  std::string bytes;
  bytes.reserve(text.size());
  for (std::size_t position = 0; position < text.size(); ++position) {
    char32_t code_point = text[position];
    if (is_high_surrogate(text[position]) && position + 1 < text.size() && is_low_surrogate(text[position + 1])) {
      code_point = 0x10000 + ((code_point & 0x3FF) << 10) + (text[++position] & 0x3FF);
    } else if (is_high_surrogate(text[position]) || is_low_surrogate(text[position])) {
      code_point = replacement_character;
    }
    append_utf8(bytes, code_point);
  }
  return bytes;
}

char16_t fold(char16_t unit) {
  static const UnitTable folded = [] {
    UnitTable table{};
    for (std::size_t i = 0; i < table.size(); ++i) table[i] = to_utf16(lowercase(to_utf8(std::u16string(1, base_letters[i])))).front();
    return table;
  }();
  return unit < folded_units ? folded[unit] : unit;
}

std::string without_diacritics(std::string_view text) {
  std::u16string units;
  for (const char16_t unit : to_utf16(text)) {
    if (!is_combining_mark(unit)) units += base_letter(unit);
  }
  return to_utf8(units);
}
