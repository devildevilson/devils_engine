#include <array>
#include <limits>
#include <string>

#include <doctest/doctest.h>

#include <devils_engine/bindings/critical_error.h>
#include <devils_engine/lyricist/catalog.h>
#include <devils_engine/lyricist/lua_catalog.h>
#include <devils_engine/utils/error.h>

using namespace devils_engine;
using namespace devils_engine::lyricist;

namespace {

catalog_schema schema() {
  return {
    {{"transfer", {{"actor", "character_ref"}, {"count", "integer", good_sign::negative}, {"recipient", "faction_ref"}}}},
    {{"character_ref", {{"", {}}, {"given_name", {"accusative"}}}}, {"faction_ref", {{"", {}}}}},
    {"resolve"}};
}

entity_label read_entity(const entity_ref& ref, const std::string_view property, const std::string_view form,
                         const std::string_view language) {
  if (ref.type == "character_ref") {
    CHECK(property == "given_name");
    CHECK(form == "accusative");
    return {language == "ru" ? "Ирину" : "Irina", ref.id, "portrait"};
  }
  if (ref.id != 2) return {language == "ru" ? "неизвестная фракция" : "unknown faction", {}, {}};
  return {language == "ru" ? "Дом Пепла" : "House of Ash", ref.id, "shield"};
}

constexpr auto translations = R"tavl(
en = {
  address_form = { character = { king = "Your Majesty" } }
  term = "%%resolve{Resolve +10% \\}} and \\%%"
  transfer = "%%{actor.given_name:accusative} → %%{recipient|quoted} ×%%{count}"
}
ru = {
  address_form = { character = { king = "ваше величество" } }
  transfer = "×%%{count} · %%{actor.given_name:accusative} → фракция %%{recipient|quoted}"
}
)tavl";

bool rejects_template(const std::string_view input, const std::string_view expected) {
  const std::array layers{catalog_layer{{"experiment", "localization/messages.tavl"},
                                        {{"en", "transfer", std::string(input)}},
                                        {}}};
  try {
    (void)catalog::compile(schema(), layers, "en");
  } catch (const utils::critical_error& error) {
    const std::string_view message(error.what());
    return message.contains("language 'en'") && message.contains("key 'transfer'") &&
           message.contains("module 'experiment'") && message.contains("localization/messages.tavl") &&
           message.contains("template byte") && message.contains(expected);
  }
  return false;
}

} // namespace

TEST_CASE("layered TAVL, term escapes and fallback coverage") {
  const std::array layers{
    read_catalog_tavl({"mod", "override.tavl"}, R"(ru = { address_form = { character = { king = "Государь" } } })"),
    read_catalog_tavl({"core", "messages.tavl"}, translations),
    read_catalog_tavl({"mod", "language.tavl"}, "de = {}")};
  const std::array<std::string_view, 1> required{"address_form.character.king"};
  const auto compiled = catalog::compile(schema(), layers, "en", required);
  const auto king = *compiled.find("address_form.character.king");
  const auto ru = *compiled.find_language("ru");
  const auto en = *compiled.find_language("en");
  CHECK(compiled.format(ru, king).plain_text() == "Государь");
  CHECK(compiled.format(en, king).plain_text() == "Your Majesty");
  CHECK(compiled.source(ru, king).module == "mod");
  CHECK(compiled.source(en, king).file == "messages.tavl");
  CHECK(compiled.fallback_keys(ru) == std::vector<std::string_view>{"term"});
  const auto de = compiled.find_language("de");
  REQUIRE(de);
  CHECK(compiled.fallback_keys(*de).size() == 3);
  const auto term = compiled.format(ru, *compiled.find("term"));
  CHECK(term.language == "en");
  REQUIRE(term.fragments.size() == 2);
  CHECK(term.fragments.front().term == "resolve");
  CHECK(term.plain_text() == "Resolve +10% } and %%");

  const std::array<std::string_view, 1> missing{"deleted.key"};
  CHECK_THROWS_WITH_AS(catalog::compile(schema(), layers, "en", missing),
                       doctest::Contains("missing required key 'deleted.key'"), utils::critical_error);
}

TEST_CASE("visible entity metadata, localized forms and numeric polarity") {
  const std::array layers{read_catalog_tavl({"core", "messages.tavl"}, translations)};
  const auto compiled = catalog::compile(schema(), layers, "en");
  const auto transfer = *compiled.find("transfer");
  const auto ru = *compiled.find_language("ru");
  const auto en = *compiled.find_language("en");
  std::array<value, 3> values{entity_ref{"character_ref", UINT64_MAX}, int64_t{-3}, entity_ref{"faction_ref", 2}};
  const auto russian = compiled.format(ru, transfer, values, read_entity);
  CHECK(russian.plain_text() == "×-3 · Ирину → фракция «Дом Пепла»");
  REQUIRE(russian.fragments.size() == 6);
  CHECK(russian.fragments[1].number_tone == tone::favorable);
  REQUIRE(russian.fragments[3].link);
  CHECK(russian.fragments[3].link->id == UINT64_MAX);
  CHECK(russian.fragments[5].icon == "shield");
  CHECK(russian.fragments[5].text == "«Дом Пепла»");

  values[1] = std::numeric_limits<int64_t>::max();
  values[2] = entity_ref{"faction_ref", 3};
  const auto english = compiled.format(en, transfer, values, read_entity);
  CHECK(english.plain_text() == "Irina → “unknown faction” ×9223372036854775807");
  CHECK(english.fragments.back().number_tone == tone::unfavorable);
  CHECK_FALSE(english.fragments[2].link);
  CHECK(english.fragments[2].icon.empty());

  values[1] = int64_t{0};
  CHECK(compiled.format(en, transfer, values, read_entity).fragments.back().number_tone == tone::neutral);
  values[2] = entity_ref{"character_ref", 3};
  CHECK_THROWS_WITH_AS(compiled.format(ru, transfer, values, read_entity),
                       doctest::Contains("expected value of type 'faction_ref'"), utils::critical_error);
}

TEST_CASE("resource and markup diagnostics identify the input") {
  CHECK(rejects_template("%%resovle{Resolve}", "registered term"));
  CHECK(rejects_template("%%{actro}", "declared argument slot"));
  CHECK(rejects_template("%%{actor.given_name", "closing '}'"));
  CHECK(rejects_template("%%{actor.nickname}", "property registered"));
  CHECK(rejects_template("%%{actor.given_name:locative}", "form registered"));
  CHECK(rejects_template("%%{count.title}", "compatible with type 'integer'"));
  CHECK(rejects_template("%%{actor} %%{count}", "required argument"));
  CHECK(rejects_template("%%resolve", "after %%"));
  CHECK(rejects_template("%%|shadow{Bold}", "unique 'bold' or 'italic' style"));
  CHECK(rejects_template("%%|bold{Unclosed", "closing '}' for label"));
  CHECK(rejects_template("%%{actor|bold|bold}", "unique 'bold', 'italic' or 'quoted' modifier"));
  CHECK(rejects_template("%%{actor|italic|}", "unique 'bold', 'italic' or 'quoted' modifier"));
  CHECK_THROWS_WITH_AS(read_catalog_tavl({"mod", "broken.tavl"}, "en = { same = 'a', same = 'b' }"),
                       doctest::Contains("repeated field 'same'"), utils::critical_error);
  CHECK_THROWS_WITH_AS(read_catalog_tavl({"mod", "broken.tavl"}, "en = { item = 7 }"),
                       doctest::Contains("quoted translation"), utils::critical_error);

  const std::array layers{
    read_catalog_tavl({"mod", "good.tavl"}, "en = { label = 'Good' }"),
    read_catalog_tavl({"core", "bad.tavl"}, "en = { label = '%%broken' }")};
  CHECK_THROWS_WITH_AS(catalog::compile({}, layers, "en"), doctest::Contains("bad.tavl"), utils::critical_error);
}

TEST_CASE("fallback formats entity properties and quotes in the template language") {
  const std::array layers{
    read_catalog_tavl({"core", "messages.tavl"}, translations),
    read_catalog_tavl({"core", "fallback.tavl"}, "de = {}")};
  const auto compiled = catalog::compile(schema(), layers, "en");
  const auto de = *compiled.find_language("de");
  const std::array<value, 3> values{entity_ref{"character_ref", 1}, int64_t{-3}, entity_ref{"faction_ref", 2}};
  const auto result = compiled.format(de, *compiled.find("transfer"), values, read_entity);
  CHECK(result.language == "en");
  CHECK(result.plain_text() == "Irina → “House of Ash” ×-3");
}

TEST_CASE("text styles and quoting compose without changing semantic metadata or plain text") {
  const std::array layers{read_catalog_tavl({"core", "styles.tavl"}, R"(
    en = {
      transfer = "%%|italic{Introduce} %%{actor.given_name:accusative} → %%{recipient|quoted|bold|italic} ×%%{count|bold}"
    }
  )")};
  const auto compiled = catalog::compile(schema(), layers, "en");
  const auto language = *compiled.find_language("en");
  const std::array<value, 3> values{entity_ref{"character_ref", 1}, int64_t{-3}, entity_ref{"faction_ref", 2}};
  const auto result = compiled.format(language, *compiled.find("transfer"), values, read_entity);
  CHECK(result.plain_text() == "Introduce Irina → “House of Ash” ×-3");
  REQUIRE(result.fragments.size() == 7);
  CHECK(result.fragments[0].style.italic);
  CHECK_FALSE(result.fragments[0].style.bold);
  CHECK_FALSE(result.fragments[1].style.italic);
  CHECK(result.fragments[4].style.bold);
  CHECK(result.fragments[4].style.italic);
  CHECK(result.fragments[4].icon == "shield");
  REQUIRE(result.fragments[4].link);
  CHECK(result.fragments[4].link->id == 2);
  CHECK(result.fragments[6].style.bold);
  CHECK(result.fragments[6].number_tone == tone::favorable);
}

TEST_CASE("Lua receives one owned result with named values and exact link IDs") {
  const std::array layers{read_catalog_tavl({"core", "messages.tavl"}, translations)};
  const auto compiled = catalog::compile(schema(), layers, "en");
  lua_catalog adapter(compiled, *compiled.find_language("ru"), read_entity);
  sol::state lua;
  lua.open_libraries(sol::lib::base);
  bindings::install_critical_error_policy(lua.lua_state());
  adapter.bind(lua.globals());
  lua["actor"] = entity_ref{"character_ref", UINT64_MAX};
  lua["faction"] = entity_ref{"faction_ref", 2};
  const auto result = lua.safe_script(R"(
    saved = localize('transfer', {recipient = faction, actor = actor, count = -3})
    assert(saved.language == 'ru')
    assert(saved.fragments[2].tone == 'favorable')
    assert(saved.fragments[4].icon == 'portrait')
    assert(saved.fragments[4].link.id == '18446744073709551615')
    assert(saved.fragments[6].text == '«Дом Пепла»')
    assert(localize('address_form.character.king').text == 'ваше величество')
  )",
                                      sol::script_pass_on_error);
  bindings::rethrow_critical_error(lua.lua_state());
  REQUIRE(result.valid());

  adapter.select_language(*compiled.find_language("en"));
  const auto switched = lua.safe_script(R"(
    assert(localize('address_form.character.king').text == 'Your Majesty')
    assert(saved.language == 'ru')
  )",
                                        sol::script_pass_on_error);
  bindings::rethrow_critical_error(lua.lua_state());
  CHECK(switched.valid());

  (void)lua.safe_script("pcall(localize, 'transfer', {recipient = faction, actor = actor, count = -3.5})",
                        sol::script_pass_on_error);
  CHECK_THROWS_WITH_AS(bindings::rethrow_critical_error(lua.lua_state()),
                       doctest::Contains("argument 'count': expected 'integer'"), utils::critical_error);
}
