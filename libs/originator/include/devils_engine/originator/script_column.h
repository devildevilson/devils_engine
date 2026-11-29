#ifndef DEVILS_ENGINE_ORIGINATOR_SCRIPT_COLUMN_H
#define DEVILS_ENGINE_ORIGINATOR_SCRIPT_COLUMN_H

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#include "workspace.h"

// Привязки чистой DS-программы к полям формы. Столбец даёт значение на точку, скаляр —
// одно на весь вызов. Текст разбирает DS, исполнение идёт через его process_batch.
// Каждый одновременный вызов держит собственные VM-контексты в column_workspace.

namespace devils_engine {
namespace originator {

class column_program {
public:
  // Сколько значений в пакете за один проход.
  static constexpr size_t lanes = column_workspace::lanes;

  ~column_program() noexcept;
  column_program(const column_program&) = delete;
  column_program& operator=(const column_program&) = delete;

  // Компилирует текст против имён столбцов и скаляров. Неизвестное имя — отказ.
  // predicate задаёт ожидаемый тип bool вместо double. Случайность, списки и диагностика
  // запрещены для форм. try_compile возвращает причину отказа, compile поднимает utils::error.
  static std::expected<std::unique_ptr<column_program>, std::string> try_compile(
                                                 const std::string_view& name, const std::string_view& source,
                                                 const std::span<const std::string> columns,
                                                 const std::span<const std::string> scalars,
                                                 const bool predicate = false);
  static std::unique_ptr<column_program> compile(const std::string_view& name, const std::string_view& source,
                                                 const std::span<const std::string> columns,
                                                 const std::span<const std::string> scalars,
                                                 const bool predicate = false);

  const std::string& name() const noexcept;
  // Какие столбцы программа читает: остальные вызывающий может не готовить.
  const std::vector<uint8_t>& used_columns() const noexcept;
  size_t workspace_bytes() const noexcept;

  // n <= lanes значений; columns[i] — n значений столбца i (неиспользуемые могут быть nullptr),
  // scalars[i] — скаляр i; out — n результатов.
  void run(const size_t n, const std::span<const double* const> columns, const std::span<const double> scalars,
           double* out, column_workspace& workspace) const;

  // One-shot convenience: no capacity survives this call. Repeated calls use the explicit workspace.
  void run_once(const size_t n, const std::span<const double* const> columns, const std::span<const double> scalars,
           double* out) const;

private:
  struct implementation;
  struct workspace_storage;
  explicit column_program(std::unique_ptr<implementation> state) noexcept;
  std::unique_ptr<implementation> state_;
};

} // namespace originator
} // namespace devils_engine

#endif
