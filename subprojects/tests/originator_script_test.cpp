#include <array>
#include <stdexcept>
#include <string>
#include <vector>

#include <doctest/doctest.h>

#include "devils_engine/originator/script_program.h"
#include "devils_engine/thread/atomic_pool.h"

using namespace devils_engine;

namespace {
using field_pair = std::pair<std::string_view, std::string_view>;

constexpr size_t count = 4096;

originator::buffer make_cells() {
  const std::vector<field_pair> fields = {
    {"height", "v1"},
    {"moisture", "v1"},
    {"biome", "ub1"},
    {"scripted", "v1"},
  };
  auto layout = originator::make_buffer_layout(originator::storage_kind::soa, fields, "cells");
  originator::buffer cells("cells", std::move(layout), count);

  auto height = cells.field(cells.find_field("height"));
  auto moisture = cells.field(cells.find_field("moisture"));
  for (size_t i = 0; i < count; ++i) {
    height.set(i, double(i % 100) / 100.0);
    moisture.set(i, double(i % 37) / 37.0);
  }
  return cells;
}

originator::field_ref writable(originator::buffer& b, const std::string_view& name) {
  return originator::field_ref{&b, &b, b.find_field(name)};
}

originator::field_ref readable(const originator::buffer& b, const std::string_view& name) {
  return originator::field_ref{&b, nullptr, b.find_field(name)};
}
} // namespace

TEST_CASE("generation formulas read vector components without materializing fields") {
  const std::vector<field_pair> fields{{"position", "v3"}, {"out", "d1"}};
  for (const auto storage : {originator::storage_kind::aos, originator::storage_kind::soa}) {
    originator::buffer cells("vector", originator::make_buffer_layout(storage, fields, "vector"), 32);
    for (size_t i = 0; i < cells.count(); ++i) {
      cells.field(0).set(i, i + 1, 0);
      cells.field(0).set(i, -double(i), 1);
      cells.field(0).set(i, double(i) * 0.25, 2);
    }
    const std::vector<std::string> names{"position"};
    const std::array<originator::field_type, 1> types{cells.field(0).type()};
    const auto program = originator::script_program::compile("vector", "pow(position_x, 2) + position_y - position_z",
      names, originator::script_program::result_kind::number, types);
    originator::dispatch_script(*program, std::vector{readable(cells, "position")}, std::vector{writable(cells, "out")},
      {}, 1, 0, cells.count(), "vector", nullptr);
    for (size_t i = 0; i < cells.count(); ++i)
      CHECK(cells.field(1).get(i) == (i + 1) * (i + 1) - double(i) * 1.25);
    const std::vector<std::string> ambiguous{"position", "position_y"};
    const std::array<originator::field_type, 2> bad_types{types[0], cells.field(1).type()};
    CHECK_THROWS(originator::script_program::compile("ambiguous", "position_y", ambiguous,
      originator::script_program::result_kind::number, bad_types));
  }
}

TEST_CASE("generation rolls match in scalar, batched and split dispatches") {
  auto cells = make_cells();
  const std::vector<std::string> names{"height"};
  constexpr auto kind = originator::script_program::result_kind::number;
  constexpr std::string_view source = "{ chance, chance }";
  const auto scalar = originator::script_program::compile("rolls", source, names, kind, {}, {},
    originator::script_backend::virtual_machine);
  const auto batch = originator::script_program::compile("rolls", source, names, kind);
  const std::array inputs{readable(cells, "height")};
  const std::array expected{writable(cells, "moisture")};
  const std::array actual{writable(cells, "scripted")};
  originator::dispatch_script(*scalar, inputs, expected, {}, 9, 0, count, "rolls", nullptr);
  originator::dispatch_script(*batch, inputs, actual, {}, 9, 0, 17, "rolls", nullptr);
  originator::dispatch_script(*batch, inputs, actual, {}, 9, 17, count, "rolls", nullptr);
  const auto rolls = cells.field(cells.find_field("scripted"));
  const auto reference = cells.field(cells.find_field("moisture"));
  CHECK(rolls.get(0) != rolls.get(1));
  for (size_t i = 0; i < count; ++i) REQUIRE(rolls.get(i) == reference.get(i));
}

TEST_CASE("scripted gather reduces a separate domain with explicit parameters and stable ties") {
  using namespace originator;
  const std::vector<field_pair> fields{{"amount", "d1"}, {"out", "d1"}};
  buffer own("own", make_buffer_layout(storage_kind::soa, fields, "own"), 8192);
  buffer other("other", make_buffer_layout(storage_kind::aos, fields, "other"), 3);
  for (size_t i = 0; i < own.count(); ++i) own.field(0).set(i, double(i));
  other.field(0).set(0, 2); other.field(0).set(1, 5); other.field(0).set(2, 5);
  const std::vector<std::string> names{"amount", "other_amount"}, parameter_names{"gain"};
  const std::array<field_type, 2> types{own.field(0).type(), other.field(0).type()};
  const auto program = script_program::compile("gather", "other_amount*param_gain + amount", names,
    script_program::result_kind::number, types, parameter_names);
  const std::vector<field_ref> inputs{{&own, nullptr, 0}, {&other, nullptr, 0}};
  const std::vector<field_ref> outputs{{&own, &own, 1}};
  parameters params; params.set_number("gain", 2);
  std::array<script_reduction, 1> reduction{};
  script_gather_call call;
  call.program = program.get(); call.inputs = inputs; call.own_inputs = 1;
  call.outputs = outputs; call.params = &params; call.other_count = 3;
  call.reductions = reduction; call.end = own.count(); call.step = "gather";
  dispatch_gather_program(call, nullptr);
  for (size_t i = 0; i < own.count(); ++i) CHECK(own.field(1).get(i) == double(i) + 10);
  thread::atomic_pool pool(8);
  dispatch_gather_program(call, &pool);
  for (size_t i = 0; i < own.count(); ++i) CHECK(own.field(1).get(i) == double(i) + 10);
  reduction[0].operation = script_reduction::kind::argmax;
  dispatch_gather_program(call, nullptr);
  for (size_t i = 0; i < own.count(); ++i) CHECK(own.field(1).get(i) == 1); // равный score сохраняет первого
  call.other_count = 0;
  dispatch_gather_program(call, nullptr);
  for (size_t i = 0; i < own.count(); ++i) CHECK(own.field(1).get(i) == 0);
  call.other_count = 4;
  CHECK_THROWS(check_gather_program(call));
  call.other_count = 3;
  parameters missing;
  call.params = &missing;
  CHECK_THROWS(check_gather_program(call));
}

TEST_CASE("originator script reads buffer fields by their declared names") {
  auto cells = make_cells();

  const std::vector<std::string> names = {"height", "moisture"};
  const auto program = originator::script_program::compile("mix", "height * 2 + moisture", names,
                                                           originator::script_program::result_kind::number);

  CHECK(program->input_count() == 2);
  // Апертура не выбрана автором, а следует из того, что зарегистрировано.
  CHECK(program->shape() == originator::aperture::pointwise);

  const std::vector<originator::field_ref> inputs{readable(cells, "height"), readable(cells, "moisture")};
  const std::vector<originator::field_ref> outputs{writable(cells, "scripted")};

  const originator::parameters no_params;
  originator::dispatch_script(*program, inputs, outputs, no_params, 1, 0, count, "test", nullptr);

  const auto height = cells.field(cells.find_field("height"));
  const auto moisture = cells.field(cells.find_field("moisture"));
  const auto scripted = cells.field(cells.find_field("scripted"));

  for (size_t i = 0; i < count; i += 71) {
    CHECK(scripted.get(i) == doctest::Approx(height.get(i) * 2.0 + moisture.get(i)));
  }
}

TEST_CASE("originator script classifies with the same rule as the native tool") {
  auto cells = make_cells();

  originator::tool_registry tools;
  tools.add_standard_tools();

  originator::parameters params;
  params.set_number("sea_level", 0.5);
  params.set_number("dry", 0.35);
  params.set_number("wet", 0.65);

  const std::vector<originator::field_ref> inputs{readable(cells, "height"), readable(cells, "moisture")};
  const std::vector<originator::field_ref> native_out{writable(cells, "biome")};
  originator::dispatch(*tools.find("classify"), inputs, native_out, params, 1, 0, count, "native", nullptr);

  const std::vector<std::string> names = {"height", "moisture"};
  // Инфиксное сравнение в `condition` у select эта версия devils_script не принимает (там ждут
  // строчную форму и ищут ФУНКЦИЮ '<'), а value_or принимает его как обычное булево выражение.
  const auto program = originator::script_program::compile("biome", R"(
    { value_or = { height < 0.5, 0,
      value_or = { moisture < 0.35, 1,
      value_or = { moisture < 0.65, 2, 3 } } } }
  )", names, originator::script_program::result_kind::number);

  const std::vector<originator::field_ref> script_out{writable(cells, "scripted")};
  originator::dispatch_script(*program, inputs, script_out, params, 1, 0, count, "script", nullptr);

  const auto native = cells.field(cells.find_field("biome"));
  const auto scripted = cells.field(cells.find_field("scripted"));
  for (size_t i = 0; i < count; ++i) {
    CHECK(native.get(i) == scripted.get(i));
  }
}

TEST_CASE("originator script predicate writes one or zero") {
  auto cells = make_cells();

  const std::vector<std::string> names = {"height"};
  const auto program = originator::script_program::compile("is_land", "height > 0.5", names,
                                                           originator::script_program::result_kind::predicate);

  const std::vector<originator::field_ref> inputs{readable(cells, "height")};
  const std::vector<originator::field_ref> outputs{writable(cells, "scripted")};
  const originator::parameters no_params;
  originator::dispatch_script(*program, inputs, outputs, no_params, 1, 0, count, "test", nullptr);

  const auto height = cells.field(cells.find_field("height"));
  const auto scripted = cells.field(cells.find_field("scripted"));
  for (size_t i = 0; i < count; i += 13) {
    CHECK(scripted.get(i) == (height.get(i) > 0.5 ? 1.0 : 0.0));
  }
}

TEST_CASE("originator script gives the same bytes at any number of threads") {
  const std::vector<std::string> names = {"height", "moisture"};
  const auto program = originator::script_program::compile("mix", "height * 3 - moisture", names,
                                                           originator::script_program::result_kind::number);

  auto reference = make_cells();
  {
    const std::vector<originator::field_ref> inputs{readable(reference, "height"), readable(reference, "moisture")};
    const std::vector<originator::field_ref> outputs{writable(reference, "scripted")};
    const originator::parameters no_params;
    originator::dispatch_script(*program, inputs, outputs, no_params, 99, 0, count, "test", nullptr);
  }
  const auto expected = reference.field(reference.find_field("scripted"));

  for (const size_t threads : {size_t(1), size_t(3), size_t(7)}) {
    thread::atomic_pool pool(threads);
    auto cells = make_cells();
    const std::vector<originator::field_ref> inputs{readable(cells, "height"), readable(cells, "moisture")};
    const std::vector<originator::field_ref> outputs{writable(cells, "scripted")};
    const originator::parameters no_params;
    originator::dispatch_script(*program, inputs, outputs, no_params, 99, 0, count, "test", &pool);

    const auto actual = cells.field(cells.find_field("scripted"));
    bool identical = true;
    for (size_t i = 0; i < count; ++i) {
      identical = identical && actual.get(i) == expected.get(i);
    }
    CHECK(identical);
  }
}

TEST_CASE("originator script refuses bindings it was not compiled against") {
  auto cells = make_cells();

  const std::vector<std::string> names = {"height", "moisture"};
  const auto program = originator::script_program::compile("mix", "height + moisture", names,
                                                           originator::script_program::result_kind::number);

  const std::vector<originator::field_ref> outputs{writable(cells, "scripted")};

  // Порядок привязок перепутан: скрипт считал бы одно, а получал другое.
  const std::vector<originator::field_ref> swapped{readable(cells, "moisture"), readable(cells, "height")};
  const originator::parameters no_params;
  CHECK_THROWS_AS(originator::dispatch_script(*program, swapped, outputs, no_params, 1, 0, count, "test", nullptr),
                  std::runtime_error);

  // Не то число входов.
  const std::vector<originator::field_ref> short_list{readable(cells, "height")};
  CHECK_THROWS_AS(originator::dispatch_script(*program, short_list, outputs, no_params, 1, 0, count, "test", nullptr),
                  std::runtime_error);

  // Выход привязан на чтение.
  const std::vector<originator::field_ref> inputs{readable(cells, "height"), readable(cells, "moisture")};
  const std::vector<originator::field_ref> read_only{readable(cells, "scripted")};
  CHECK_THROWS_AS(originator::dispatch_script(*program, inputs, read_only, no_params, 1, 0, count, "test", nullptr),
                  std::runtime_error);

  // Два входа с одинаковым именем неразличимы внутри скрипта.
  const std::vector<std::string> duplicated = {"height", "height"};
  CHECK_THROWS_AS(originator::script_program::compile("bad", "height", duplicated,
                                                      originator::script_program::result_kind::number),
                  std::runtime_error);
}

TEST_CASE("originator script reads its thresholds from step parameters") {
  auto cells = make_cells();

  const std::vector<std::string> names = {"height", "moisture"};
  // Правило живёт в скрипте, числа — в конфиге. Скрипт не хардкодит пороги, которые автор хочет крутить.
  const auto program = originator::script_program::compile("biome", R"(
    { value_or = { height < ctx:arg:sea_level, 0,
      value_or = { moisture < ctx:arg:dry, 1,
      value_or = { moisture < ctx:arg:wet, 2, 3 } } } }
  )", names, originator::script_program::result_kind::number);

  REQUIRE(program->argument_names().size() == 3);

  const std::vector<originator::field_ref> inputs{readable(cells, "height"), readable(cells, "moisture")};
  const std::vector<originator::field_ref> outputs{writable(cells, "scripted")};

  originator::parameters params;
  params.set_number("sea_level", 0.5);
  params.set_number("dry", 0.35);
  params.set_number("wet", 0.65);

  originator::dispatch_script(*program, inputs, outputs, params, 1, 0, count, "climate", nullptr);

  const auto height = cells.field(cells.find_field("height"));
  const auto moisture = cells.field(cells.find_field("moisture"));
  const auto biome = cells.field(cells.find_field("scripted"));

  const auto expected = [](const double h, const double m) {
    if (h < 0.5) return 0.0;
    if (m < 0.35) return 1.0;
    if (m < 0.65) return 2.0;
    return 3.0;
  };
  for (size_t i = 0; i < count; ++i) {
    CHECK(biome.get(i) == expected(height.get(i), moisture.get(i)));
  }

  // Другие пороги — другой результат, при том же скрипте и том же буфере.
  originator::parameters raised;
  raised.set_number("sea_level", 2.0);
  raised.set_number("dry", 0.35);
  raised.set_number("wet", 0.65);
  originator::dispatch_script(*program, inputs, outputs, raised, 1, 0, count, "climate", nullptr);
  for (size_t i = 0; i < count; i += 97) {
    CHECK(biome.get(i) == 0.0); // порог выше любой высоты => всё вода
  }

  // Забытый параметр — громкая ошибка с именем аргумента, а не молчаливый нуль.
  originator::parameters incomplete;
  incomplete.set_number("sea_level", 0.5);
  CHECK_THROWS_AS(originator::dispatch_script(*program, inputs, outputs, incomplete, 1, 0, count, "climate", nullptr),
                  std::runtime_error);
}

TEST_CASE("originator script cannot carry a saved value from one element to the next") {
  // `ctx_save` — конструкция языка, а не регистрируемая функция, поэтому в программу генератора она
  // попадает наравне со всем остальным. А saved-слот живёт в контексте, контекст живёт на ЧАНК, и
  // `clear()` его содержимое не трогает. Значит программа, читающая слот, который на ЭТОМ элементе не
  // сохраняла, БРАЛА БЫ значение предыдущего элемента — и результат зависел бы от того, где легла
  // граница чанка, то есть от числа потоков. Поле при этом выглядело бы правдоподобным, так что по
  // результату генерации такую потерю не видно.
  //
  // Теперь слоты сбрасываются на каждый элемент, и чтение несохранённого слота — ГРОМКИЙ отказ, а не
  // чужое значение. Это и правильный ответ: такая программа не pointwise, значит исполняться она не
  // должна вообще, а не должна давать разный ответ при разном числе потоков.
  auto cells = make_cells();
  const auto height = cells.field(cells.find_field("height"));
  // Первый элемент обязан идти по СОХРАНЯЮЩЕЙ ветке: иначе отказ случился бы и без сброса слотов, и
  // тест не отличал бы одно от другого.
  REQUIRE(height.get(0) < 0.5);

  const std::vector<std::string> names = {"height"};
  const auto program = originator::script_program::compile(
    "leak", "{ value_or = { height < 0.5, { ctx_save = { keep = height }, ctx:saved:keep }, ctx:saved:keep } }",
    names, originator::script_program::result_kind::number);
  REQUIRE(program->input_count() == 1);

  const std::vector<originator::field_ref> inputs{readable(cells, "height")};
  const std::vector<originator::field_ref> outputs{writable(cells, "scripted")};
  const originator::parameters params;

  // Диапазон, где ветка сохранения проходит на КАЖДОМ элементе, законен и считается.
  size_t saving = 0;
  while (saving < count && height.get(saving) < 0.5) {
    ++saving;
  }
  REQUIRE(saving > 1);
  originator::dispatch_script(*program, inputs, outputs, params, 1, 0, saving, "test", nullptr);

  const auto scripted = cells.field(cells.find_field("scripted"));
  for (size_t i = 0; i < saving; ++i) {
    CHECK(scripted.get(i) == doctest::Approx(height.get(i)));
  }

  // А стоит диапазону захватить элемент, на котором слот не записан, — отказ, и он не зависит от
  // того, как диапазон разбит.
  CHECK_THROWS_AS(originator::dispatch_script(*program, inputs, outputs, params, 1, 0, count, "test", nullptr),
                  std::exception);
  CHECK_THROWS_AS(
    originator::dispatch_script(*program, inputs, outputs, params, 1, saving, saving + 1, "test", nullptr),
    std::exception);
}

TEST_CASE("originator VM lists belong to an element and cannot accumulate across a chunk") {
  auto cells=make_cells();
  for(size_t i=0;i<8;++i) cells.field(cells.find_field("height")).set(i,1);
  const auto program=originator::script_program::compile("lists",
    "{ ctx:list:xs = { add_to = height }, ctx:list:xs = { sum = this } }",
    std::vector<std::string>{"height"},originator::script_program::result_kind::number);
  CHECK_FALSE(originator::script_footprint(*program,1).has_value());
  const std::vector inputs{readable(cells,"height")};
  const std::vector outputs{writable(cells,"scripted")};
  originator::dispatch_script(*program,inputs,outputs,{},1,0,8,"lists",nullptr);
  for(size_t i=0;i<8;++i) CHECK(cells.field(cells.find_field("scripted")).get(i)==1);
}
