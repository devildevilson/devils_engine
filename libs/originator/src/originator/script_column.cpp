#include "devils_engine/originator/script_column.h"

#include <algorithm>
#include <array>
#include <format>
#include <limits>
#include <stdexcept>

#include <devils_script/basic_functions.h>
#include <devils_script/context.h>
#include <devils_script/system.h>

#include "devils_engine/act/script_math.h"
#include "devils_engine/utils/error.h"
#include "script_math.h"

// Shape values enter DS as typed saved slots, so DS can include their loads in
// batch regions. The field sampler owns the columns and all execution storage.
namespace devils_engine::originator {
namespace {
namespace ds = devils_script;

std::string binding_slot_name(const size_t index) {
  // Spaces keep these slots outside the vocabulary of ctx:saved paths in user scripts.
  return std::format("originator binding {}", index);
}

void register_binding(ds::system& system, const std::string& name, const size_t index) {
  using command = ds::system::command_data;
  constexpr auto type = ds::utils::type_name<double>();
  system.register_function(command{
    .name = name,
    .expected_scope = ds::scope_type_name<void>(),
    .return_type = type,
    .argument_types = {},
    .function_signature = "double()",
    .priority = 0,
    .arg_count = 0,
    .assoc = command::associativity::left,
    .type = command::ftype::function_t,
    .init = [key = binding_slot_name(index)](ds::system::emitter& emitter, const ds::system::command_block& call) {
      if (call.args_count() != 0) emitter.sys->raise_error(std::format("'{}' takes no arguments", call.name()));
      auto& program = *emitter.scr;
      auto slot = program.find_saved(key);
      if (slot == SIZE_MAX) {
        slot = program.saved.size();
        program.saved.push_back({emitter.sys->store_string(&program, key), ds::utils::type_name<double>()});
      }
      emitter.emit(ds::basicf::pushctxvalue, int64_t(slot));
      return call.size();
    },
    .description_kind = ds::container::description_node_kind::function
  });
}
} // namespace

struct column_program::implementation {
  struct binding {
    size_t index;
    size_t slot;
  };
  struct argument {
    size_t index;
    size_t slot;
    bool boolean;
  };

  std::string name;
  ds::script_container program;
  std::vector<uint8_t> used_columns;
  std::vector<binding> columns;
  std::vector<binding> scalars;
  std::vector<argument> arguments;
  size_t scalar_count = 0;
  bool predicate = false;
};

struct column_program::workspace_storage final : column_workspace::storage {
  std::vector<ds::context> contexts;
  ds::batch_workspace batch;
  std::vector<ds::batch_input> inputs;

  size_t retained_bytes() const noexcept override {
    size_t bytes = sizeof(*this) + contexts.capacity() * sizeof(ds::context);
    bytes += batch.bytes() + inputs.capacity() * sizeof(ds::batch_input);
    for (const auto& ctx : contexts) {
      for (const auto* stack : {&ctx.stack, &ctx.saved_stack, &ctx.args_stack}) {
        bytes += stack->_data.capacity() * sizeof(ds::stack_element) + stack->_types.capacity() * sizeof(std::string_view);
      }
    }
    return bytes;
  }
};

column_program::column_program(std::unique_ptr<implementation> state) noexcept : state_(std::move(state)) {}
column_program::~column_program() noexcept = default;

const std::string& column_program::name() const noexcept { return state_->name; }
const std::vector<uint8_t>& column_program::used_columns() const noexcept { return state_->used_columns; }

size_t column_program::workspace_bytes() const noexcept {
  const auto& program = state_->program;
  const size_t slots = program.max_stack + program.max_saved + ds::context::script_arguments_size;
  size_t bytes = sizeof(workspace_storage) + std::min(lanes, ds::container::max_independent_batch_size) *
    (sizeof(ds::context) + slots * (sizeof(ds::stack_element) + sizeof(std::string_view)));
  bytes += detail::batch_column_bytes + (state_->columns.size() + state_->scalars.size()) * sizeof(ds::batch_input);
  return bytes;
}

std::expected<std::unique_ptr<column_program>, std::string> column_program::try_compile(
    const std::string_view& name, const std::string_view& source, const std::span<const std::string> columns,
    const std::span<const std::string> scalars, const bool predicate) {
  const auto refuse = [name](const std::string_view reason) {
    return std::unexpected(std::format("originator column script '{}': {}", name, reason));
  };

  ds::container compiled;
  try {
    ds::system system;
    system.init_basic_functions();
    act::init_deterministic_math(system);
    detail::add_generation_math(system);
    system.toggle_safety(); // Bindings and local types are checked before execution, as in run_script.
    ds::system::parse_context parse;
    // Shape bindings occupy saved slots alongside the script's own locals.
    parse.max_saved_limit = std::numeric_limits<uint16_t>::max();
    for (size_t i = 0; i < columns.size(); ++i) register_binding(system, columns[i], i);
    for (size_t i = 0; i < scalars.size(); ++i) {
      if (scalars[i].starts_with("ctx:arg:")) continue;
      if (std::find(columns.begin(), columns.end(), scalars[i]) != columns.end()) continue;
      register_binding(system, scalars[i], columns.size() + i);
    }
    if (predicate) system.compile_text<bool, void>(name, source, parse, compiled);
    else system.compile_text<double, void>(name, source, parse, compiled);
  } catch (const std::runtime_error& error) {
    return refuse(error.what());
  }
  if (!compiled.lists.empty() || compiled.max_lists != 0) return refuse("shape scripts cannot use lists");
  if (std::ranges::any_of(compiled.cmds, [](const auto& cmd) { return cmd.fp == &ds::pushchance; })) {
    return refuse("shape scripts cannot use chance or random");
  }
  for (const auto& node : compiled.block_descs) {
    const auto word = compiled.get_string(node.name);
    if (word == "trace" || word == "assert") return refuse("shape scripts cannot use trace or assert");
  }

  auto state = std::make_unique<implementation>();
  state->name = name;
  state->predicate = predicate;
  state->scalar_count = scalars.size();
  state->used_columns.resize(columns.size());
  for (size_t i = 0; i < columns.size(); ++i) {
    const auto slot = compiled.find_saved(binding_slot_name(i));
    if (slot == SIZE_MAX) continue;
    state->used_columns[i] = 1;
    state->columns.push_back({i, slot});
  }
  for (size_t i = 0; i < scalars.size(); ++i) {
    const auto slot = compiled.find_saved(binding_slot_name(columns.size() + i));
    if (slot != SIZE_MAX) state->scalars.push_back({i, slot});
  }
  for (size_t slot = 0; slot < compiled.args.size(); ++slot) {
    const auto arg = std::format("ctx:arg:{}", compiled.get_arg_name(slot));
    const auto found = std::find(scalars.begin(), scalars.end(), arg);
    if (found == scalars.end()) return refuse(std::format("argument '{}' has no scalar binding", arg));
    const auto type = compiled.args[slot].type;
    const bool boolean = type == ds::utils::type_name<bool>();
    if (!boolean && type != ds::utils::type_name<double>()) {
      return refuse(std::format("argument '{}' requires '{}', expected double or bool", arg, type));
    }
    state->arguments.push_back({size_t(found - scalars.begin()), slot, boolean});
  }
  state->program = std::move(compiled).strip_description();
  return std::unique_ptr<column_program>(new column_program(std::move(state)));
}

std::unique_ptr<column_program> column_program::compile(
    const std::string_view& name, const std::string_view& source, const std::span<const std::string> columns,
    const std::span<const std::string> scalars, const bool predicate) {
  auto compiled = try_compile(name, source, columns, scalars, predicate);
  if (!compiled) utils::error{}("{}", compiled.error());
  return std::move(*compiled);
}

void column_program::run(const size_t n, const std::span<const double* const> columns,
                         const std::span<const double> scalars, double* out, column_workspace& workspace) const {
  const auto& s = *state_;
  if (n > lanes) utils::error{}("originator column script '{}': {} values, a pass holds {}", name(), n, lanes);
  if (scalars.size() < s.scalar_count) {
    utils::error{}("originator column script '{}': {} scalars given, {} declared", name(), scalars.size(), s.scalar_count);
  }
  if (n == 0) return;
  for (const auto& binding : s.columns) {
    if (binding.index >= columns.size() || columns[binding.index] == nullptr) {
      utils::error{}("originator column script '{}': column {} is read but not given", name(), binding.index);
    }
  }

  constexpr size_t width = std::min(lanes, ds::container::max_independent_batch_size);
  if (!workspace.state) workspace.state = std::make_unique<workspace_storage>();
  auto& storage = static_cast<workspace_storage&>(*workspace.state);
  auto& contexts = storage.contexts;
  const size_t active = std::min(n, width);
  if (contexts.capacity() < active) contexts.reserve(active);
  while (contexts.size() < active) contexts.emplace_back(s.program.max_stack, s.program.max_saved);
  std::array<ds::context*, width> rows;
  for (size_t lane = 0; lane < active; ++lane) {
    auto& ctx = contexts[lane];
    if (ctx.stack._data.size() < s.program.max_stack || ctx.saved_stack._data.size() < s.program.max_saved) {
      ctx = ds::context(std::max(ctx.stack._data.size(), s.program.max_stack),
                        std::max(ctx.saved_stack._data.size(), s.program.max_saved));
    }
    rows[lane] = &ctx;
  }

  for (size_t first = 0; first < n; first += width) {
    const auto count = std::min(width, n - first);
    // A single row takes DS's scalar path. Seed it directly to skip batch validation.
    const bool use_bound_inputs = count > 1;
    for (size_t lane = 0; lane < count; ++lane) {
      auto& ctx = *rows[lane];
      ctx.clear();
      if (!use_bound_inputs) {
        for (const auto& binding : s.columns) ctx.set_saved(binding.slot, columns[binding.index][first + lane]);
        for (const auto& binding : s.scalars) ctx.set_saved(binding.slot, scalars[binding.index]);
      }
      for (const auto& arg : s.arguments) {
        if (arg.boolean) ctx.set_arg(arg.slot, scalars[arg.index] != 0.0);
        else ctx.set_arg(arg.slot, scalars[arg.index]);
      }
    }
    const auto batch = std::span(rows).first(count);
    if (use_bound_inputs) {
      auto& inputs = storage.inputs;
      inputs.clear();
      inputs.reserve(s.columns.size() + s.scalars.size());
      for (const auto& binding : s.columns) {
        const std::span values(columns[binding.index] + first, count);
        inputs.push_back(ds::batch_input::rows(binding.slot, values));
      }
      for (const auto& binding : s.scalars)
        inputs.push_back(ds::batch_input::common(binding.slot, scalars[binding.index]));
      s.program.process_batch(batch, inputs, ds::batch_order::independent, &storage.batch);
    } else {
      s.program.process(rows[0]);
    }
    for (size_t lane = 0; lane < count; ++lane) {
      out[first + lane] = s.predicate ? double(rows[lane]->get_return<bool>()) : rows[lane]->get_return<double>();
    }
  }
}

void column_program::run_once(const size_t n, const std::span<const double* const> columns,
                              const std::span<const double> scalars, double* out) const {
  column_workspace workspace;
  run(n, columns, scalars, out, workspace);
}
} // namespace devils_engine::originator
