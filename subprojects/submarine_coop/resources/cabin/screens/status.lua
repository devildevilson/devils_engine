-- Экран статуса: состояние модулей щитка. Фильтр и выбранная строка — состояние экрана в лодке,
-- их видит и прохожий.
local kit = require("screens/kit")
local names = { "SWITCH", "RELAY", "TERMINAL" }
local labels = { arcing = "ARC", burnt = "BURNT", burning = "FIRE", fixed = "OK" }
local tints = { arcing = 0x9bdfee, burnt = 0xccaa84, burning = 0xff9473, fixed = kit.mint }
-- Фильтр переключается нажатием в любом месте шапки.
local header = kit.rect(0, 0, 1, 0.22)

local function draw(view, operator, cmd)
  kit.begin(operator)
  local status = view.status
  kit.text(kit.rect(0.065, 0.038, 0.36, 0.18), "STATUS", 47)
  kit.button(kit.rect(0.50, 0.055, 0.43, 0.14), status.faults_only and "FAULTS ONLY" or "ALL SYSTEMS", kit.tile, 27)
  if kit.pressed(header) then cmd:send("set_status_filter", not status.faults_only) end
  local row = kit.row_pressed()
  if row then cmd:send("status_select", row) end
  kit.fill(kit.rect(0.075, 0.22, 0.85, 0.006), kit.selected)
  kit.fill(kit.rect(0.12, 0.275, 0.105, 0.56), kit.tile, 11)
  local all_fixed = true
  for i, condition in ipairs(view.breaker.condition) do
    local fixed = condition == "fixed"
    all_fixed = all_fixed and fixed
    if not (status.faults_only and fixed) then
      local r = kit.rows[i]
      kit.fill(kit.rect(0.155, r.y + r.h * 0.5 - 0.021, 0.035, 0.042), fixed and kit.mint or 0xff9473, 5)
      kit.fill(kit.rect(0.27, r.y, 0.66, r.h), status.module == i and kit.selected or kit.tile, 4)
      kit.text(kit.rect(0.299, r.y, 0.39, r.h), names[i], 30)
      kit.text(kit.rect(0.695, r.y, 0.21, r.h), labels[condition], 29, tints[condition], "right")
    end
  end
  if status.faults_only and all_fixed then
    kit.text(kit.rect(0.30, 0.32, 0.61, 0.18), "NO FAULTS", 41, kit.mint)
  end
  kit.finish()
end

return draw
