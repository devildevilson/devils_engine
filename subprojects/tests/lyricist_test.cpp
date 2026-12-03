#include <array>
#include <limits>
#include <string>

#include <doctest/doctest.h>

#include <devils_engine/bindings/critical_error.h>
#include <devils_engine/lyricist/catalog.h>
#include <devils_engine/lyricist/lua_catalog.h>
#include <devils_engine/utils/error.h>
#include <devils_script/system.h>

using namespace devils_engine;
using namespace devils_engine::lyricist;

namespace {

catalog_schema schema() {
  return {
    {{"transfer", {{"actor", "character_ref"}, {"count", "integer", good_sign::negative}, {"recipient", "faction_ref"}}},
     {"chance", {{"rate", "real"}}}},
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

constexpr auto translations_en = R"tavl(
address_form = { character = { king = "Your Majesty" } }
chance = "%%{rate|percent:2}"
term = "%%resolve{Resolve +10% \\}} and \\%%"
transfer = "%%{actor.given_name:accusative} → %%{recipient|quoted} ×%%{count}"
)tavl";

constexpr auto translations_ru = R"tavl(
address_form = { character = { king = "ваше величество" } }
chance = "%%{rate|percent:2}"
transfer = "×%%{count} · %%{actor.given_name:accusative} → фракция %%{recipient|quoted}"
)tavl";

bool rejects_template(const std::string_view input, const std::string_view expected) {
  const std::array layers{catalog_layer{{"experiment", "localization/en/messages.tavl"},
                                        {{"en", "transfer", std::string(input)}},
                                        {}}};
  try {
    (void)catalog::compile(schema(), layers, "en");
  } catch (const utils::critical_error& error) {
    const std::string_view message(error.what());
    return message.contains("language 'en'") && message.contains("key 'transfer'") &&
           message.contains("module 'experiment'") && message.contains("localization/en/messages.tavl") &&
           message.contains("template byte") && message.contains(expected);
  }
  return false;
}

} // namespace

TEST_CASE("layered TAVL, term escapes and fallback coverage") {
  const std::array layers{
    read_catalog_tavl({"mod", "localization/ru/override.tavl"}, "ru", R"(address_form = { character = { king = "Государь" } })"),
    read_catalog_tavl({"core", "localization/en/messages.tavl"}, "en", translations_en),
    read_catalog_tavl({"core", "localization/ru/messages.tavl"}, "ru", translations_ru),
    catalog_layer{{"core", "fixture"}, {}, {"de"}}};
  const std::array<std::string_view, 1> required{"address_form.character.king"};
  const auto compiled = catalog::compile(schema(), layers, "en", required);
  const auto king = *compiled.find("address_form.character.king");
  const auto ru = *compiled.find_language("ru");
  const auto en = *compiled.find_language("en");
  CHECK(compiled.format(ru, king).plain_text() == "Государь");
  CHECK(compiled.format(en, king).plain_text() == "Your Majesty");
  CHECK(compiled.source(ru, king).module == "mod");
  CHECK(compiled.source(en, king).file == "localization/en/messages.tavl");
  CHECK(compiled.fallback_keys(ru) == std::vector<std::string_view>{"term"});
  const auto de = compiled.find_language("de");
  REQUIRE(de);
  CHECK(compiled.fallback_keys(*de).size() == 4);
  const auto term = compiled.format(ru, *compiled.find("term"));
  CHECK(term.language == "en");
  REQUIRE(term.fragments.size() == 2);
  CHECK(term.fragments.front().term == "resolve");
  CHECK(term.plain_text() == "Resolve +10% } and %%");

  const std::array<std::string_view, 1> missing{"deleted.key"};
  CHECK_THROWS_WITH_AS(catalog::compile(schema(), layers, "en", missing),
                       doctest::Contains("missing required key 'deleted.key'"), utils::critical_error);
  auto layers_with_extra = layers;
  layers_with_extra[2].translations.push_back({"ru", "only_in_ru", "Лишний ключ"});
  CHECK_THROWS_WITH_AS(catalog::compile(schema(), layers_with_extra, "en"),
                       doctest::Contains("fallback language 'en': missing required key 'only_in_ru'"), utils::critical_error);
}

TEST_CASE("visible entity metadata, localized forms and numeric polarity") {
  const std::array layers{
    read_catalog_tavl({"core", "localization/en/messages.tavl"}, "en", translations_en),
    read_catalog_tavl({"core", "localization/ru/messages.tavl"}, "ru", translations_ru)};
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
  const auto bad_type = compiled.format(ru, transfer, values, read_entity);
  CHECK(bad_type.plain_text() == "[transfer]");
  CHECK(bad_type.error.contains("expected value of type 'faction_ref'"));
  CHECK(bad_type.language == "ru");
  values[2] = entity_ref{"faction_ref", 2};
  CHECK(compiled.format(ru, transfer, values).error.contains("missing reader for entity type 'character_ref'"));
  CHECK(compiled.format(language_id{123456}, transfer, values, read_entity).error.contains("language index 123456 outside"));
  CHECK(compiled.format(ru, message_id{123456}).plain_text() == "[localization]");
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
  CHECK(rejects_template("%%{count|fixed:2}", "numeric format for a real argument"));
  CHECK(rejects_template("%%{actor|percent:2}", "numeric format for a real argument"));
  CHECK_THROWS_WITH_AS(read_catalog_tavl({"mod", "broken.tavl"}, "en", "same = 'a'\nsame = 'b'"),
                       doctest::Contains("repeated field 'same'"), utils::critical_error);
  CHECK_THROWS_WITH_AS(read_catalog_tavl({"mod", "broken.tavl"}, "en", "item = 7"),
                       doctest::Contains("quoted translation"), utils::critical_error);
  for (const auto empty : {"", " \t\n", "// translations pending\n"}) {
    CHECK_THROWS_WITH_AS(read_catalog_tavl({"mod", "localization/ru/empty.tavl"}, "ru", empty),
                         doctest::Contains("expected at least one translated key"), utils::critical_error);
  }
  CHECK_THROWS_WITH_AS(read_catalog_tavl({"mod", "localization/ru/empty.tavl"}, "ru", "journal = {}"),
                       doctest::Contains("language 'ru' key 'journal' module 'mod' file 'localization/ru/empty.tavl'"),
                       utils::critical_error);
  CHECK(rejects_template("", "nonempty translation text"));
  CHECK(rejects_template(" \t\n", "nonempty translation text"));

  const std::array layers{
    read_catalog_tavl({"mod", "good.tavl"}, "en", "label = 'Good'"),
    read_catalog_tavl({"core", "bad.tavl"}, "en", "label = '%%broken'")};
  CHECK_THROWS_WITH_AS(catalog::compile({}, layers, "en"), doctest::Contains("bad.tavl"), utils::critical_error);
  const std::array blank_layers{
    read_catalog_tavl({"mod", "localization/en/good.tavl"}, "en", "label = 'Good'"),
    read_catalog_tavl({"core", "localization/en/blank.tavl"}, "en", "label = ''")};
  CHECK_THROWS_WITH_AS(catalog::compile({}, blank_layers, "en"),
                       doctest::Contains("language 'en' key 'label' module 'core' file 'localization/en/blank.tavl'"),
                       utils::critical_error);
}

TEST_CASE("fallback formats entity properties and quotes in the template language") {
  const std::array layers{
    read_catalog_tavl({"core", "localization/en/messages.tavl"}, "en", translations_en),
    catalog_layer{{"core", "fixture"}, {}, {"de"}}};
  const auto compiled = catalog::compile(schema(), layers, "en");
  const auto de = *compiled.find_language("de");
  const std::array<value, 3> values{entity_ref{"character_ref", 1}, int64_t{-3}, entity_ref{"faction_ref", 2}};
  const auto result = compiled.format(de, *compiled.find("transfer"), values, read_entity);
  CHECK(result.language == "en");
  CHECK(result.plain_text() == "Irina → “House of Ash” ×-3");
}

TEST_CASE("text styles and quoting compose without changing semantic metadata or plain text") {
  const std::array layers{read_catalog_tavl({"core", "styles.tavl"}, "en", R"(
    chance = "%%{rate|percent:2}"
    transfer = "%%|italic{Introduce} %%{actor.given_name:accusative} → %%{recipient|quoted|bold|italic} ×%%{count|bold}"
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

TEST_CASE("real formats use a dot, exact display precision and one percent scale in every catalog language") {
  const catalog_schema spec{{{"result", {{"amount", "real", good_sign::negative}}}}, {}, {}};
  constexpr auto number_format = R"(result = "%%{amount} / %%{amount|fixed:2} / %%{amount|percent:2} / %%{amount|percent:0}")";
  const std::array layers{
    read_catalog_tavl({"core", "localization/en/numbers.tavl"}, "en", number_format),
    read_catalog_tavl({"core", "localization/ru/numbers.tavl"}, "ru", number_format)};
  const auto compiled = catalog::compile(spec, layers, "en");
  const auto id = *compiled.find("result");
  const auto ru = *compiled.find_language("ru");
  const std::array<value, 1> negative{-0.125};
  CHECK(compiled.format(ru, id, negative).plain_text() == "-0.125 / -0.12 / -12.50% / -12%");
  const auto en = *compiled.find_language("en");
  CHECK(compiled.format(en, id, negative).plain_text() == compiled.format(ru, id, negative).plain_text());

  const auto near_zero = compiled.format(ru, id, std::array<value, 1>{-0.00003});
  REQUIRE(near_zero.fragments.size() == 7);
  CHECK(near_zero.fragments[0].text == "-0.00003");
  CHECK(near_zero.fragments[0].number_tone == tone::favorable);
  CHECK(near_zero.fragments[2].text == "0.00");
  CHECK(near_zero.fragments[2].number_tone == tone::neutral);
  CHECK(near_zero.fragments[4].text == "0.00%");
  CHECK(near_zero.fragments[4].number_tone == tone::neutral);
  CHECK(near_zero.fragments[6].text == "0%");

  const auto positive = compiled.format(ru, id, std::array<value, 1>{1234567.5});
  CHECK(positive.plain_text() == "1234567.5 / 1234567.50 / 123456750.00% / 123456750%");
  CHECK(positive.fragments[2].number_tone == tone::unfavorable);
  CHECK(compiled.format(ru, id, std::array<value, 1>{-0.0}).plain_text() == "0 / 0.00 / 0.00% / 0%");

  const auto large = compiled.format(ru, id, std::array<value, 1>{std::numeric_limits<double>::max()});
  CHECK(large.fragments[4].text == large.fragments[2].text.substr(0, large.fragments[2].text.size() - 3) + "00.00%");
  for (const auto number : {std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN()}) {
    const auto invalid = compiled.format(ru, id, std::array<value, 1>{number});
    CHECK(invalid.plain_text() == "[result]");
    CHECK(invalid.error.contains("not a finite real value"));
  }
}

TEST_CASE("real modifiers and their decimal counts are checked when compiling a resource") {
  const catalog_schema spec{{{"stat", {{"x", "real"}}}}, {}, {}};
  const auto compile = [&](const std::string_view text) {
    const std::array layers{catalog_layer{{"core", "numbers.tavl"}, {{"en", "stat", std::string(text)}}, {}}};
    return catalog::compile(spec, layers, "en");
  };
  CHECK_THROWS_WITH_AS(compile("%%{x|fixed:}"), doctest::Contains("fraction digit count"), utils::critical_error);
  CHECK_THROWS_WITH_AS(compile("%%{x|percent:-2}"), doctest::Contains("fraction digit count"), utils::critical_error);
  CHECK_THROWS_WITH_AS(compile("%%{x|fixed:9999999999}"), doctest::Contains("fraction digit count"), utils::critical_error);
  CHECK_THROWS_WITH_AS(compile("%%{x|fixed:2|percent:2}"), doctest::Contains("one numeric format"), utils::critical_error);
  CHECK_THROWS_WITH_AS(compile("%%{x|quoted}"), doctest::Contains("compatible with type 'real'"), utils::critical_error);
}

TEST_CASE("plural selection uses the raw count and the language of the chosen translation") {
  const catalog_schema specs{{{"items", {{"count", "integer"}}, selection_schema{selection_kind::plural, "count"}},
                              {"weight", {{"count", "real"}}, selection_schema{selection_kind::plural, "count"}},
                              {"english_only", {{"count", "integer"}}, selection_schema{selection_kind::plural, "count"}}},
                             {},
                             {}};
  const std::array layers{
    read_catalog_tavl({"mod", "override.tavl"}, "ru", "items = { few = 'modified few' }"),
    read_catalog_tavl({"core", "localization/en/plural.tavl"}, "en", R"(
      items = { one = "one", other = "other" }
      labels = { one = "single", other = "multiple" }
      weight = { one = "one", other = "%%{count|fixed:0} other" }
      english_only = { one = "English one", other = "English other" }
    )"),
    read_catalog_tavl({"core", "localization/ru/plural.tavl"}, "ru", R"(
      items = { one = "one", few = "few", many = "many", other = "other" }
      weight = { one = "one", many = "many", other = "%%{count|fixed:0} other" }
    )"),
    read_catalog_tavl({"core", "localization/ja/plural.tavl"}, "ja", R"(items = { other = "%%{count} 点" })")};
  const auto compiled = catalog::compile(specs, layers, "en");
  const auto en = *compiled.find_language("en");
  const auto ru = *compiled.find_language("ru");
  const auto ja = *compiled.find_language("ja");
  const auto items = *compiled.find("items");
  const auto weight = *compiled.find("weight");
  const auto english_only = *compiled.find("english_only");
  auto format = [&](const language_id language, const message_id id, const value& count) {
    return compiled.format(language, id, std::span(&count, 1));
  };

  CHECK_FALSE(compiled.find("items.few"));
  CHECK_FALSE(compiled.find("labels"));
  CHECK(compiled.format(en, *compiled.find("labels.one")).plain_text() == "single");
  CHECK(format(ru, items, int64_t{-1}).plain_text() == "one");
  CHECK(format(ru, items, int64_t{0}).plain_text() == "many");
  CHECK(format(ru, items, int64_t{11}).plain_text() == "many");
  CHECK(format(ru, items, int64_t{14}).plain_text() == "many");
  CHECK(format(ru, items, int64_t{21}).plain_text() == "one");
  CHECK(format(ru, items, int64_t{22}).plain_text() == "modified few");
  CHECK(format(ru, items, int64_t{25}).plain_text() == "many");
  CHECK(format(ru, items, std::numeric_limits<int64_t>::min()).plain_text() == "many");
  CHECK(format(en, items, int64_t{-1}).plain_text() == "one");
  CHECK(format(en, items, int64_t{21}).plain_text() == "other");
  CHECK(format(ja, items, int64_t{1}).plain_text() == "1 点");
  CHECK(format(ru, weight, 1.0).plain_text() == "one");
  CHECK(format(ru, weight, 1.25).plain_text() == "1 other");
  CHECK(format(ru, weight, 2.0).plain_text() == "2 other");
  CHECK(format(en, weight, 1.25).plain_text() == "1 other");
  const auto fallback = format(ru, english_only, int64_t{21});
  CHECK(fallback.language == "en");
  CHECK(fallback.plain_text() == "English other");
  CHECK(compiled.source(ru, items, std::array<value, 1>{int64_t{22}}).module == "mod");
  CHECK(compiled.source(ru, items, std::array<value, 1>{int64_t{23}}).file == "override.tavl");
  CHECK(compiled.source(ru, items, std::array<value, 1>{int64_t{25}}).module == "core");
  CHECK(compiled.source(ru, items).module == "core");
}

TEST_CASE("named selection and entity forms work together in one message") {
  const catalog_schema specs{
    {{"audience",
      {{"actor", "character_ref"}, {.name = "register", .type = "choice", .choices = {"formal", "familiar"}}},
      selection_schema{selection_kind::named, "register"}}},
    {{"character_ref", {{"", {}}, {"given_name", {"accusative", "dative"}}, {"title", {"dative"}}}}},
    {}};
  const std::array layers{read_catalog_tavl({"core", "audience.tavl"}, "ru", R"(
    audience = {
      formal = "Передать доклад %%{actor.title:dative} %%{actor.given_name:dative}."
      other = "Позвать %%{actor.given_name:accusative}."
    }
  )")};
  const auto compiled = catalog::compile(specs, layers, "ru");
  const auto ru = *compiled.find_language("ru");
  const auto id = *compiled.find("audience");
  const auto read = [](const entity_ref& ref, const std::string_view property, const std::string_view form,
                       const std::string_view language) -> entity_label {
    CHECK(language == "ru");
    if (property == "title") {
      CHECK(form == "dative");
      return {"княгине", {}, {}};
    }
    CHECK(property == "given_name");
    return {form == "dative" ? "Ирине" : "Ирину", ref.id, "portrait"};
  };
  std::array<value, 2> values{entity_ref{"character_ref", 1}, std::string("formal")};
  const auto formal = compiled.format(ru, id, values, read);
  CHECK(formal.plain_text() == "Передать доклад княгине Ирине.");
  REQUIRE(formal.fragments[3].link);
  CHECK(formal.fragments[3].link->id == 1);
  CHECK(formal.fragments[3].icon == "portrait");
  values[1] = std::string("familiar");
  CHECK(compiled.format(ru, id, values, read).plain_text() == "Позвать Ирину.");
  values[1] = std::string("typo");
  const auto invalid = compiled.format(ru, id, values, read);
  CHECK(invalid.plain_text() == "[audience]");
  CHECK(invalid.error.contains("undeclared choice 'typo'"));
}

TEST_CASE("catalog verification rejects malformed selection groups and branches") {
  const catalog_schema specs{{{"items", {{"count", "integer"}, {"place", "text"}}, selection_schema{selection_kind::plural, "count"}}}, {}, {}};
  const auto compile = [&](const std::string_view text) {
    const std::array layers{read_catalog_tavl({"core", "broken.tavl"}, "en", text)};
    return catalog::compile(specs, layers, "en");
  };
  CHECK_THROWS_WITH_AS(compile("items = '%%{place}'"), doctest::Contains("table of branches"),
                       utils::critical_error);
  CHECK_THROWS_WITH_AS(compile("items = { one = '%%{place}' }"), doctest::Contains("missing required branch 'other'"),
                       utils::critical_error);
  const std::array missing_other{
    read_catalog_tavl({"core", "items.tavl"}, "en", R"(items = { other = "%%{place}" })"),
    read_catalog_tavl({"core", "broken.tavl"}, "ru", R"(items = { one = "%%{place}" })")};
  CHECK_THROWS_WITH_AS(catalog::compile(specs, missing_other, "en"),
                       doctest::Contains("language 'ru' key 'items' module 'core' file 'broken.tavl'"), utils::critical_error);
  CHECK_THROWS_WITH_AS(compile("items = { few = '%%{place}', other = '%%{place}' }"),
                       doctest::Contains("unknown branch 'few'"), utils::critical_error);
  CHECK_THROWS_WITH_AS(compile("items = { one = { variant = '%%{place}' }, other = '%%{place}' }"),
                       doctest::Contains("unknown branch 'one.variant'"), utils::critical_error);
  CHECK_THROWS_WITH_AS(compile("items = { one = {}, other = '%%{place}' }"),
                       doctest::Contains("key 'items.one'"), utils::critical_error);
  CHECK_THROWS_WITH_AS(compile("items = {}"), doctest::Contains("empty block"), utils::critical_error);
  CHECK_THROWS_WITH_AS(compile("items = { one = '', other = '%%{place}' }"),
                       doctest::Contains("nonempty translation text"), utils::critical_error);
  CHECK_THROWS_WITH_AS(compile("items = { one = '%%{place}', other = 'somewhere' }"),
                       doctest::Contains("'place', expected required argument"), utils::critical_error);
  auto invalid = specs;
  invalid.messages.front().selection->argument = "place";
  CHECK_THROWS_WITH_AS(catalog::compile(invalid, {}, "en"), doctest::Contains("selector 'place' must name a declared numeric argument"),
                       utils::critical_error);
}

TEST_CASE("a DS string script selects a literal localization key") {
  devils_script::system ds;
  ds.init_basic_functions();
  ds.init_math();
  const auto program = ds.parse<std::string_view, void>("offer_key", R"(
    {
      { condition = ctx:arg:score > 0.0, "offer.accepted" },
      "offer.refused"
    }
  )");
  const std::array layers{read_catalog_tavl({"core", "offer.tavl"}, "en", R"(
    offer = { accepted = "Offer accepted", refused = "Offer refused" }
  )")};
  const auto catalog = lyricist::catalog::compile({}, layers, "en");
  const auto language = *catalog.find_language("en");
  for (const auto score : {1.0, -1.0}) {
    devils_script::context ctx;
    ctx.set_arg(program.find_arg("score"), score);
    program.process(&ctx);
    REQUIRE(ctx.is_return<std::string_view>());
    const auto id = catalog.find(ctx.get_return<std::string_view>());
    REQUIRE(id);
    CHECK(catalog.format(language, *id).plain_text() == (score > 0 ? "Offer accepted" : "Offer refused"));
  }
}

TEST_CASE("Lua receives one owned result with named values and exact link IDs") {
  const std::array layers{
    read_catalog_tavl({"core", "localization/en/messages.tavl"}, "en", translations_en),
    read_catalog_tavl({"core", "localization/ru/messages.tavl"}, "ru", translations_ru)};
  const auto compiled = catalog::compile(schema(), layers, "en");
  lua_catalog adapter(compiled, *compiled.find_language("ru"), read_entity);
  sol::state lua;
  lua.open_libraries(sol::lib::base, sol::lib::string);
  bindings::install_critical_error_policy(lua.lua_state());
  adapter.bind(lua.globals());
  lua["actor"] = entity_ref{"character_ref", UINT64_MAX};
  lua["faction"] = entity_ref{"faction_ref", 2};
  const auto result = lua.safe_script(R"(
    transfer_key = l.key('transfer')
    king_key = l.key('address_form.character.king')
    assert(type(transfer_key) == 'number')
    saved = l(transfer_key, {recipient = faction, actor = actor, count = -3})
    assert(saved.language == 'ru')
    assert(saved.fragments[2].tone == 'favorable')
    assert(saved.fragments[4].icon == 'portrait')
    assert(saved.fragments[4].link.id == '18446744073709551615')
    assert(saved.fragments[6].text == '«Дом Пепла»')
    assert(l(king_key).text == 'ваше величество')
    assert(localize('address_form.character.king').text == l(king_key).text)
    assert(l('chance', {rate = 0.125}).text == '12.50%')
    assert(l(l.key('chance'), {rate = 1}).text == '100.00%')
  )",
                                      sol::script_pass_on_error);
  bindings::rethrow_critical_error(lua.lua_state());
  REQUIRE(result.valid());

  adapter.select_language(*compiled.find_language("en"));
  const auto switched = lua.safe_script(R"(
    assert(l(king_key).text == 'Your Majesty')
    assert(saved.language == 'ru')
  )",
                                        sol::script_pass_on_error);
  bindings::rethrow_critical_error(lua.lua_state());
  CHECK(switched.valid());

  const auto malformed = lua.safe_script(R"(
    local function check(result, expected, error_part)
      assert(result.text == expected)
      assert(type(result.language) == 'string')
      assert(#result.fragments == 1 and result.fragments[1].text == expected)
      assert(result.error:find(error_part, 1, true))
    end
    local missing = l.key('missing.name')
    assert(missing == 'missing.name')
    check(l(missing), '[missing.name]', 'missing from the compiled catalog')
    assert(l.key(false) == nil and l.key() == nil)
    check(l(), '[localization]', 'expects a string key')
    check(l(l.key(false)), '[localization]', 'expects a string key')
    check(l(0.0), '[localization]', 'nonnegative message index')
    check(l(123456), '[localization]', 'message index 123456 outside')
    check(l(transfer_key), '[transfer]', 'got 0 values')
    check(l(transfer_key, false), '[transfer]', 'expected a table')
    check(l(transfer_key, {}), '[transfer]', "argument 'actor'")
    check(l(transfer_key, {recipient = faction, actor = actor, count = -3.5}),
          '[transfer]', "argument 'count': expected 'integer'")
    check(l(transfer_key, {typo = true}), '[transfer]', "undeclared argument 'typo'")
    check(l(transfer_key, {'count'}), '[transfer]', 'expected named arguments')
    local infinite = 1 / 0
    check(localize('chance', infinite), '[chance]', 'expected a table')
    check(l('chance', {rate = infinite}), '[chance]', 'not a finite real value')
    local ok = l(king_key, nil)
    assert(ok.text == 'Your Majesty' and ok.error == nil)
  )",
                                         sol::script_pass_on_error);
  bindings::rethrow_critical_error(lua.lua_state());
  if (!malformed.valid()) {
    const sol::error error = malformed;
    FAIL(std::string(error.what()));
  }
}
