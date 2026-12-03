#include "preview.h"

#include <array>
#include <iostream>

#include <devils_engine/demiurg/module_system.h>
#include <devils_engine/lyricist/catalog_resources.h>
#include <devils_engine/playground/cli.h>
#include <devils_engine/utils/error.h>

namespace devils_engine::lc01 {

lyricist::entity_label read_entity(const lyricist::entity_ref& ref, const std::string_view property,
                                   const std::string_view form, const std::string_view language) {
  const bool russian = language == "ru";
  if (ref.type == "character_ref") {
    struct character_labels {
      uint64_t id;
      const char* icon;
      const char* label_ru;
      const char* label_en;
      std::array<const char*, 3> name_ru; // default, accusative, dative
      const char* name_en;
      const char* title_ru;
      const char* title_dative_ru;
      const char* title_en;
    };
    static constexpr character_labels characters[]{
      {1, "portrait", "Ирина (вы)", "Irina (you)", {"Ирина", "Ирину", "Ирине"}, "Irina", "княгиня", "княгине", "Princess"},
      {4, "envoy", "Мара Тихая", "Mara the Quiet", {"Мара", "Мару", "Маре"}, "Mara", "посланница", "посланнице", "Envoy"},
      {5, "marshal", "Альрик Безземельный", "Alric the Landless", {"Альрик", "Альрика", "Альрику"}, "Alric", "маршал", "маршалу", "Marshal"}};
    for (const auto& character : characters) {
      if (ref.id != character.id) continue;
      if (property == "given_name") {
        const size_t index = form == "dative" ? 2 : form == "accusative" ? 1
                                                                         : 0;
        return {russian ? character.name_ru[index] : character.name_en, ref.id, character.icon};
      }
      if (property == "title") {
        const auto title = form == "dative" ? character.title_dative_ru : character.title_ru;
        return {russian ? title : character.title_en, {}, {}};
      }
      return {russian ? character.label_ru : character.label_en, ref.id, character.icon};
    }
    return {russian ? "неизвестный персонаж" : "unknown character", {}, {}};
  }
  if (ref.id != 2) return {russian ? "неизвестная фракция" : "unknown faction", {}, {}};
  return {russian ? "Дом Пепла" : "House of Ash", ref.id, "shield"};
}

namespace {

const lyricist::catalog_schema schema{
  {{"journal.relic_transfer", {{"actor", "character_ref"}, {"count", "integer"}, {"recipient", "faction_ref"}}},
   {"journal.introduced", {{"actor", "character_ref"}}},
   {"journal.maintenance", {{"amount", "real", lyricist::good_sign::negative}, {"chance", "real"}}},
   {"journal.relics_report", {{"count", "integer"}}, lyricist::selection_schema{lyricist::selection_kind::plural, "count"}},
   {"journal.audience",
    {{"actor", "character_ref"}, {.name = "register", .type = "choice", .choices = {"formal", "familiar"}}},
    lyricist::selection_schema{lyricist::selection_kind::named, "register"}},
   {"wrap.portraits", {{"scout", "character_ref"}, {"envoy", "character_ref"}, {"marshal", "character_ref"}}},
   {"wrap.chronicle",
    {{"scout", "character_ref"}, {"envoy", "character_ref"}, {"marshal", "character_ref"}, {"faction", "faction_ref"}}}},
  {{"character_ref", {{"", {}}, {"given_name", {"accusative", "dative"}}, {"title", {"dative"}}}},
   {"faction_ref", {{"", {}}}}},
  {"resolve"}};

constexpr std::string_view required_keys[]{
  "address_form.character.king", "help.resolve", "help.fallback", "ui.basics", "ui.wrapping", "ui.hide_faction",
  "ui.reveal_faction", "ui.flip_sign", "ui.next_count", "ui.change_register", "ui.narrow", "ui.wide", "ui.resolve_tip",
  "wrap.plain", "wrap.styled", "wrap.long_word"};

void verify(const lyricist::catalog& catalog, const lyricist::language_id language) {
  const auto id = *catalog.find("journal.relic_transfer");
  const std::array<lyricist::value, 3> values{
    lyricist::entity_ref{"character_ref", 1}, int64_t{3}, lyricist::entity_ref{"faction_ref", 2}};
  const auto transfer = catalog.format(language, id, values, read_entity);
  const auto address = catalog.format(language, *catalog.find("address_form.character.king"));
  const auto help = catalog.format(language, *catalog.find("help.resolve"));
  const auto coverage = catalog.fallback_keys(language);
  const bool russian = transfer.language == "ru";
  const auto expected = russian ? "Передача реликвий ×3 · Ирина (вы) → фракция «Дом Пепла»"
                                : "Irina (you) → faction “House of Ash” · Relics transferred ×3";
  const auto expected_address = russian ? "государь" : "Your Majesty";
  if (transfer.plain_text() != expected || address.plain_text() != expected_address ||
      coverage.size() != size_t(russian) || (russian && coverage.front() != "help.fallback")) {
    utils::error{}("LC01: resource verification failed in '{}'", transfer.language);
  }
  std::cout << address.plain_text() << '\n'
            << help.plain_text() << '\n'
            << transfer.plain_text() << '\n';
  for (const auto key : coverage) {
    std::cout << "Fallback: " << key << '\n';
  }
}

} // namespace
} // namespace devils_engine::lc01

int main(const int argc, const char* const* argv) {
  using namespace devils_engine;
  CLI::App app{"Preview compiled localized messages in Nuklear"};
  std::string code = "ru";
  uint32_t frames = 0;
  bool verify_only = false;
  app.add_option("--language", code, "Initial language")->check(CLI::IsMember({"ru", "en"}));
  app.add_option("--frames", frames, "Stop after this many rendered frames (0 runs interactively)");
  app.add_flag("--verify", verify_only, "Compile and check both languages without opening a window");
  if (const auto exit = playground::parse_cli(app, argc, argv)) return *exit;

  try {
    demiurg::module_system modules(LC01_MODULE_ROOT);
    modules.load_modules({{"override", "", ""}, {"resources", "", ""}});
    modules.open_modules();
    const auto catalog = lyricist::compile_resources(modules, lc01::schema, "en", lc01::required_keys);
    modules.close_modules();

    const auto ru = catalog.find_language("ru");
    const auto en = catalog.find_language("en");
    if (!ru || !en) utils::error{}("LC01 expected 'ru' and 'en' in the compiled catalog");
    if (verify_only) {
      lc01::verify(catalog, *ru);
      lc01::verify(catalog, *en);
      lc01::verify_preview(catalog, *ru);
      return 0;
    }
    return lc01::show_preview(catalog, code == "ru" ? *ru : *en, frames);
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
