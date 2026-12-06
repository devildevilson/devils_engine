-- Экран статуса: состояние модулей щитка. Фильтр и выбранная строка — состояние экрана в лодке,
-- их видит и прохожий.
local names = { "SWITCH", "RELAY", "TERMINAL" }
local labels = { arcing = "ARC", burnt = "BURNT", burning = "FIRE", fixed = "OK" }
local tints = { arcing = 0x9bdfee, burnt = 0xccaa84, burning = 0xff9473, fixed = kit.mint }

function draw(ui, view)
  local status = view.status
  kit.text(ui, kit.rect(0.065, 0.038, 0.36, 0.18), "STATUS", 47)
  kit.button(ui, kit.rect(0.50, 0.055, 0.43, 0.14), status.faults_only and "FAULTS ONLY" or "ALL SYSTEMS", kit.tile, 27)
  ui:fill(0.075, 0.22, 0.85, 0.006, kit.selected)
  ui:fill(0.12, 0.275, 0.105, 0.56, kit.tile, 11)
  local all_fixed = true
  for i, condition in ipairs(view.breaker.condition) do
    local fixed = condition == "fixed"
    all_fixed = all_fixed and fixed
    if not (status.faults_only and fixed) then
      local row = kit.rows[i]
      ui:fill(0.155, row.y + row.h * 0.5 - 0.021, 0.035, 0.042, fixed and kit.mint or 0xff9473, 5)
      ui:fill(0.27, row.y, 0.66, row.h, status.module == i and kit.selected or kit.tile, 4)
      kit.text(ui, kit.rect(0.299, row.y, 0.39, row.h), names[i], 30)
      kit.text(ui, kit.rect(0.695, row.y, 0.21, row.h), labels[condition], 29, tints[condition], "right")
    end
  end
  if status.faults_only and all_fixed then
    kit.text(ui, kit.rect(0.30, 0.32, 0.61, 0.18), "NO FAULTS", 41, kit.mint)
  end
end

function input(event, view, operator, cmd)
  if not event.primary then return end
  if event.y < 0.22 then cmd:send("status_filter") end
  local row = kit.row_at(event.x, event.y)
  if row then cmd:send("status_select", row) end
end
