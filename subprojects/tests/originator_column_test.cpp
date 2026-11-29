#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <limits>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <doctest/doctest.h>

#include "devils_engine/originator/buffer.h"
#include "devils_engine/originator/script_column.h"
#include "devils_engine/originator/script_program.h"

using namespace devils_engine;

// Колоночный исполнитель ds против виртуальной машины ds: одна программа, одни данные, один ответ.
namespace {
using field_pair = std::pair<std::string_view, std::string_view>;

constexpr size_t count = 1000;

// Формула, похожая на форму поля: расстояние, ветвление, локаль, блок-сумма и набор функций.
constexpr std::string_view source =
  "{\n"
  "  ctx_save = { d = sqrt((a - c) * (a - c) + b * b) }\n"
  "  ctx_save = { s = smoothstep(0, 4, ctx:saved:d) }\n"
  "  value_or = { ctx:saved:d < c, min(ctx:saved:d - c, ctx:saved:s), max(ctx:saved:d * 0.5, abs(b)) }\n"
  "  select = { { condition = a > 2 and b < 1, clamp(a, 0, 1) }, { floor(b) } }\n"
  "  -1 * ctx:saved:s\n"
  "  pow(abs(a), 1.25) + 0x10 - 0x01\n"
  "}";
} // namespace

TEST_CASE("column program computes what the ds virtual machine computes") {
  const std::vector<field_pair> fields = {{"a", "d1"}, {"b", "d1"}, {"c", "d1"}, {"out", "d1"}};
  originator::buffer cells("cells", originator::make_buffer_layout(originator::storage_kind::soa, fields, "cells"), count);
  std::vector<double> a(count), b(count);
  constexpr double c = 1.75;
  for (size_t i = 0; i < count; ++i) {
    a[i] = std::sin(double(i) * 0.37) * 5.0;
    b[i] = std::cos(double(i) * 0.11) * 3.0;
    cells.field(0).set(i, a[i]);
    cells.field(1).set(i, b[i]);
    cells.field(2).set(i, c);
  }
  const std::vector<std::string> names = {"a", "b", "c"};
  const auto vm = originator::script_program::compile("vm", source, names, originator::script_program::result_kind::number, {}, {},
    originator::script_backend::virtual_machine);
  const std::vector<originator::field_ref> inputs{{&cells, nullptr, 0}, {&cells, nullptr, 1}, {&cells, nullptr, 2}};
  const std::vector<originator::field_ref> outputs{{&cells, &cells, 3}};
  originator::dispatch_script(*vm, inputs, outputs, originator::parameters{}, 1, 0, count, "column", nullptr);

  const std::vector<std::string> columns = {"a", "b"};
  const std::vector<std::string> scalars = {"c"};
  const auto column = originator::column_program::compile("column", source, columns, scalars);
  CHECK(column->used_columns()[0] == 1);
  std::vector<double> got(count);
  originator::column_workspace workspace;
  for (size_t begin = 0; begin < count; begin += originator::column_program::lanes) {
    const size_t n = std::min(originator::column_program::lanes, count - begin);
    const std::array<const double*, 2> pointers{a.data() + begin, b.data() + begin};
    const std::array<double, 1> constants{c};
    column->run(n, pointers, constants, got.data() + begin, workspace);
  }
  size_t differ = 0;
  for (size_t i = 0; i < count; ++i) differ += std::abs(got[i] - cells.field(3).get(i)) > 1e-12;
  CHECK(differ == 0);
}

// Условие считается как ds с ожидаемым bool: блок и `sequence` накапливают И с единицей «истина».
// Прежде столбцы складывали их с нулём, и `sequence` предиката давал 2 там, где ВМ давала 1, и 0
// там, где первое условие ложно, а ВМ — «истину».
TEST_CASE("column predicates combine blocks and sequences as the ds virtual machine does") {
  const std::vector<field_pair> fields = {{"a", "d1"}, {"b", "d1"}, {"out", "d1"}};
  constexpr size_t n = 64;
  originator::buffer cells("cells", originator::make_buffer_layout(originator::storage_kind::soa, fields, "cells"), n);
  std::vector<double> a(n), b(n);
  for (size_t i = 0; i < n; ++i) {
    a[i] = double(i % 4);
    b[i] = double((i / 4) % 5);
    cells.field(0).set(i, a[i]);
    cells.field(1).set(i, b[i]);
  }
  const std::vector<std::string> names = {"a", "b"};
  const std::vector<originator::field_ref> inputs{{&cells, nullptr, 0}, {&cells, nullptr, 1}};
  const std::vector<originator::field_ref> outputs{{&cells, &cells, 2}};
  for (const std::string_view predicate : {
         std::string_view{"{ sequence = { { condition = a < 2, b < 3 }, { condition = b < 4, a < 2 } } }"},
         std::string_view{"{ a < 3, b > 1 }"},
         std::string_view{"{ select = { { condition = a < 1, b > 2 }, { b < 2, a > 1 } } }"},
         std::string_view{"{ sequence = { { condition = a > 0, b > 1, a < 3 }, { condition = b > 2, a < 3 } } }"}}) {
    CAPTURE(predicate);
    const auto vm = originator::script_program::compile("vm", predicate, names, originator::script_program::result_kind::predicate,
      {}, {}, originator::script_backend::virtual_machine);
    originator::dispatch_script(*vm, inputs, outputs, originator::parameters{}, 1, 0, n, "predicate", nullptr);
    const auto column = originator::column_program::compile("column", predicate, names, {}, true);
    std::vector<double> got(n);
    originator::column_workspace workspace;
    const std::array<const double*, 2> pointers{a.data(), b.data()};
    column->run(n, pointers, {}, got.data(), workspace);
    size_t differ = 0;
    for (size_t i = 0; i < n; ++i) differ += got[i] != cells.field(2).get(i);
    CHECK(differ == 0);
  }
}

TEST_CASE("column arithmetic matches the ds virtual machine at numeric and branch boundaries") {
  using kind = originator::script_program::result_kind;
  constexpr std::pair<std::string_view, kind> formulas[] = {
    {"mix(a, b, c)", kind::number},
    {"a % b", kind::number},
    {"-7 % 4", kind::number},
    {"min(a, b)", kind::number},
    {"max(a, b)", kind::number},
    {"smoothstep(a, b, c)", kind::number},
    {"clamp(a, -0.0, 0.0)", kind::number},
    {"atan(a + 1)", kind::number},
    {"a != b", kind::predicate},
    {"a == b", kind::predicate},
    {"9007199254740992 == 9007199254740993", kind::predicate},
    {"-(9007199254740993) == -9007199254740992", kind::predicate},
    {"{ ctx_save = { big = 9223372036854775807 + 1 }, ctx:saved:big < 0 }", kind::predicate},
    {"min(0x20000000000001, 0x20000000000002) == 0x20000000000001", kind::predicate},
    {"sequence = { { condition = a > 0, a }, { condition = b > 0, -a }, { condition = c > 0, b } }", kind::number},
    {"select = { { condition = { a >= 0, b > 0 }, 1 }, { 2 } }", kind::number},
    {"switch = { value = a, { value = 1.0, 3 }, { 7 } }", kind::number},
  };
  const double nan = std::numeric_limits<double>::quiet_NaN();
  const double inf = std::numeric_limits<double>::infinity();
  const double values[][3] = {
    {1e16, 1, 1}, {-7, 4, 0.5}, {7, -4, 1}, {0, 0, 0}, {-0.0, 0.0, -0.0}, {0.0, -0.0, 0.0},
    {1, nan, 0}, {nan, 1, 2}, {inf, inf, inf}, {-inf, inf, 0.5}, {5, 5, 5}, {2, 1, 1.5},
    {2, -1, 1}, {1, 1, 1}, {0.0, 0.000001, 1},
  };
  constexpr size_t n = originator::column_program::lanes + 1;
  const std::vector<field_pair> fields = {{"a", "d1"}, {"b", "d1"}, {"c", "d1"}, {"out", "d1"}};
  originator::buffer cells("cells", originator::make_buffer_layout(originator::storage_kind::soa, fields, "cells"), n);
  std::array<std::array<double, n>, 3> data{};
  for (size_t i = 0; i < n; ++i) {
    for (size_t field = 0; field < data.size(); ++field) {
      data[field][i] = values[i % std::size(values)][field];
      cells.field(field).set(i, data[field][i]);
    }
  }
  const std::vector<std::string> names{"a", "b", "c"};
  const std::vector<originator::field_ref> inputs{{&cells, nullptr, 0}, {&cells, nullptr, 1}, {&cells, nullptr, 2}};
  const std::vector<originator::field_ref> outputs{{&cells, &cells, 3}};
  const auto equal = [](const double a, const double b) {
    return (std::isnan(a) && std::isnan(b)) || std::bit_cast<uint64_t>(a) == std::bit_cast<uint64_t>(b);
  };
  originator::column_workspace workspace;
  for (const auto& [formula, result] : formulas) {
    CAPTURE(formula);
    const auto vm = originator::script_program::compile("vm", formula, names, result, {}, {}, originator::script_backend::virtual_machine);
    originator::dispatch_script(*vm, inputs, outputs, originator::parameters{}, 1, 0, n, "column", nullptr);
    const auto column = originator::column_program::compile("column", formula, names, {}, result == kind::predicate);
    std::array<double, n> got{};
    const std::array<const double*, 3> columns{data[0].data(), data[1].data(), data[2].data()};
    column->run(n - 1, columns, {}, got.data(), workspace);
    for (size_t i = 0; i < n; ++i) {
      CAPTURE(i);
      const double expected = cells.field(3).get(i);
      if (i < n - 1) CHECK(equal(got[i], expected));
      const std::array<const double*, 3> row{columns[0] + i, columns[1] + i, columns[2] + i};
      double single = 0;
      column->run(1, row, {}, &single, workspace);
      CHECK(equal(single, expected));
    }
    got.back() = cells.field(3).get(n - 1);
    const auto automatic = originator::script_program::compile("automatic", formula, names, result);
    originator::dispatch_script(*automatic, inputs, outputs, originator::parameters{}, 1, 0, n, "column", nullptr);
    for (size_t i = 0; i < n; ++i) {
      CAPTURE(i);
      CHECK(equal(cells.field(3).get(i), got[i]));
    }
  }
}

TEST_CASE("automatic script execution preserves VM errors and skips unreachable errors") {
  const std::vector<std::string> names{"a", "b"};
  const std::vector<field_pair> fields{{"a", "d1"}, {"b", "d1"}, {"out", "d1"}};
  originator::buffer cells("cells", originator::make_buffer_layout(originator::storage_kind::soa, fields, "cells"), 2);
  cells.field(0).set(0, -1.0);
  cells.field(0).set(1, 1.0);
  cells.field(1).set(0, 2.0);
  cells.field(1).set(1, 2.0);
  const std::vector<originator::field_ref> inputs{{&cells, nullptr, 0}, {&cells, nullptr, 1}};
  const std::vector<originator::field_ref> outputs{{&cells, &cells, 2}};

  constexpr std::pair<const char*, const char*> cases[] = {
    {"value_or = { a > 0, clamp(a, b, 0), 42 }", "'clamp' lower bound"},
    {"value_or = { a > 0, 7 % 0, 42 }", "Integer remainder by zero"},
    {"switch = { value = a, { value = -1.0, 42 } }", "'switch' found no matching case"},
  };
  for (const auto& [formula, error] : cases) {
    CAPTURE(formula);
    const auto column = originator::column_program::compile("column", formula, names, {});
    const double a[]{-1.0, 1.0}, b[]{2.0, 2.0};
    const double* columns[]{a, b};
    double result[2]{};
    column->run_once(1, columns, {}, result);
    CHECK(result[0] == 42.0);
    CHECK_THROWS_WITH(column->run_once(2, columns, {}, result), doctest::Contains(error));
    const auto program = originator::script_program::compile("auto", formula, names, originator::script_program::result_kind::number);
    originator::dispatch_script(*program, inputs, outputs, originator::parameters{}, 1, 0, 1, "column", nullptr);
    CHECK(cells.field(2).get(0) == 42.0);
    CHECK_THROWS_WITH(originator::dispatch_script(*program, inputs, outputs, originator::parameters{}, 1, 1, 2, "column", nullptr),
                      doctest::Contains(error));
  }
}

TEST_CASE("column program refuses what it cannot compute") {
  const std::vector<std::string> columns = {"a"};
  const std::vector<std::string> none;
  const auto refusal = originator::column_program::try_compile("random", "{ chance < 0.5 }", columns, none);
  REQUIRE_FALSE(refusal.has_value());
  CHECK_FALSE(refusal.error().empty());
  CHECK_THROWS(originator::column_program::compile("unknown", "{ a + nope }", columns, none));
  CHECK_THROWS(originator::column_program::compile("random", "{ chance < 0.5 }", columns, none));
  CHECK_THROWS(originator::column_program::compile("trace", "{ trace = \"message\", a }", columns, none));
  CHECK_THROWS(originator::column_program::compile("list", "{ ctx:list:sum = { list = entries } }", columns, none));
}

TEST_CASE("column parser joins top level rows with the same semantics as a block") {
  const std::vector<std::string> columns{"a"};
  const std::vector<std::string> scalars;
  auto program = originator::column_program::compile("multiline", "ctx_save = { v = a * 2 }\nctx:saved:v + 3\n", columns, scalars);
  const double values[]{1, 4, -2};
  const double* inputs[]{values};
  double output[3]{};
  originator::column_workspace workspace;
  program->run(3, inputs, {}, output, workspace);
  CHECK(output[0] == 5);
  CHECK(output[1] == 11);
  CHECK(output[2] == -1);
}

TEST_CASE("caller column workspaces are reusable concurrent and explicitly releasable") {
  auto program = originator::column_program::compile("workspace", "a * 2 + 1", std::vector<std::string>{"a"}, {});
  std::array<originator::column_workspace, 8> contexts;
  std::array<std::thread, 8> workers;
  std::atomic<int> wrong = 0;
  for (size_t i = 0; i < workers.size(); ++i) workers[i] = std::thread([&, i] {
    const double input[]{double(i), double(i + 1)};
    const double* columns[]{input};
    double output[2]{};
    for (size_t n = 0; n < 200; ++n) {
      program->run(2, columns, {}, output, contexts[i]);
      if (output[0] != 2 * i + 1 || output[1] != 2 * (i + 1) + 1) ++wrong;
    }
  });
  for (auto& worker : workers) worker.join();
  CHECK(wrong == 0);
  for (auto& context : contexts) {
    CHECK(context.retained_bytes() > 0);
    context.release();
    CHECK(context.retained_bytes() == 0);
  }
}
