#include <doctest/doctest.h>

#include <stdexcept>

#include "../playgrounds/GN06_dungeon_layout/src/site_motif_resource.h"

namespace {

const std::string minimal = R"(
version = 1
profiles = [compact]
motifs = [ {
  name = laboratory
  geometry = { operation = rounded_east, width = [12], height = [10] }
  placement = { strategy = quarter_turn, entrance_edge = 5, wall_edges = [0,2,4,5] }
  presentation = { glyph = "L", colour = [125,116,95] }
} ]
)";

std::string changed(const std::string& source, const std::string_view from, const std::string_view to) {
  auto result = source;
  result.replace(result.find(from), from.size(), to);
  return result;
}

} // namespace

TEST_CASE("a site motif is independently readable geometry placement and presentation") {
  const auto catalogue = gn06::read_site_motifs(minimal);
  CHECK(catalogue.version == 1);
  CHECK(catalogue.profiles == std::vector<std::string>{"compact"});
  const auto& motif = gn06::find_site_motif(catalogue, "laboratory");
  CHECK(motif.geometry.operation == "rounded_east");
  CHECK(motif.geometry.width[0] == 12);
  CHECK(motif.placement.entrance_edge == 5);
  CHECK(motif.presentation.glyph == "L");
  CHECK_THROWS_WITH_AS(gn06::find_site_motif(catalogue, "missing"),
    "site motifs: unknown motif 'missing'", std::runtime_error);
}

TEST_CASE("motif resource refuses unknown procedures invalid dimensions and ports") {
  CHECK_THROWS_AS(gn06::read_site_motifs(changed(minimal,"rounded_east","mystery")), std::runtime_error);
  CHECK_THROWS_AS(gn06::read_site_motifs(changed(minimal,"width = [12]","width = [7]")), std::runtime_error);
  CHECK_THROWS_AS(gn06::read_site_motifs(changed(minimal,"width = [12]","width = [12,13]")), std::runtime_error);
  CHECK_THROWS_AS(gn06::read_site_motifs(changed(minimal,"entrance_edge = 5","entrance_edge = 6")), std::runtime_error);
  CHECK_THROWS_AS(gn06::read_site_motifs(changed(minimal,"quarter_turn","edge_parallel")), std::runtime_error);
  CHECK_THROWS_AS(gn06::read_site_motifs(changed(minimal,"[125,116,95]","[256,116,95]")), std::runtime_error);
  CHECK_THROWS_AS(gn06::read_site_motifs(changed(minimal,"profiles = [compact]","profiles = [compact,compact]")), std::runtime_error);

  const std::string path = R"(
version = 1
profiles = [compact]
motifs = [ {
  name = passage
  geometry = {
    operation = path, width = [36], height = [6]
    path = {
      mode = offset, l1_per_mille = [550], l1_max = [650], l2_per_mille = [200], bend = [4]
      start = { policy = trim }, end = { policy = trim }
    }
  }
  placement = { strategy = quarter_turn, entrance_edge = 3, wall_edges = [0,1,2,3] }
  presentation = { glyph = "=", colour = [100,100,100] }
} ]
)";
  REQUIRE_NOTHROW(gn06::read_site_motifs(path));
  CHECK_THROWS_WITH_AS(gn06::read_site_motifs(changed(path, "l1_max = [650]", "l1_max = [400]")),
    "site motifs: 'passage' has reversed/unsupported path range", std::runtime_error);
}
