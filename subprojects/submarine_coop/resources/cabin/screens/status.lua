-- Экран статуса: состояние модулей щитка. Фильтр и выбранная строка — состояние экрана в лодке,
-- их видит и прохожий.
local style = require("screens/style")

-- Строки экрана (позже — ключи локализации).
local text = { title = "STATUS", faults_only = "FAULTS ONLY", all = "ALL SYSTEMS", no_faults = "NO FAULTS" }
local names = { "SWITCH", "RELAY", "TERMINAL" } -- модули щитка по номеру
local labels = { arcing = "ARC", burnt = "BURNT", burning = "FIRE", fixed = "OK" }
local tints = { arcing = 0x9bdfee, burnt = 0xccaa84, burning = 0xff9473, fixed = style.mint }
local fault_lamp = 0xff9473 -- лампа неисправного модуля

local title_place = style.rect(0.065, 0.038, 0.36, 0.18)
local title_size = 47 -- кегль, px
local filter = style.rect(0.50, 0.055, 0.43, 0.14) -- кнопка фильтра, только вид
local filter_size = 27
-- Фильтр переключается нажатием в любом месте шапки.
local header = style.rect(0, 0, 1, 0.22)
local rule = style.rect(0.075, 0.22, 0.85, 0.006) -- черта под шапкой
local lamp_strip = style.rect(0.12, 0.275, 0.105, 0.56) -- подложка ламп слева от строк
local lamp_strip_radius = 11 -- px
-- Лампа модуля: x и размер в долях окна, по центру строки по высоте.
local lamp_x, lamp_w, lamp_h, lamp_half_h, lamp_radius = 0.155, 0.035, 0.042, 0.021, 5
-- Плашка модуля: название слева, состояние справа (x и ширина; y и высота — у строки).
local tile_x, tile_w, tile_radius = 0.27, 0.66, 4
local name_x, name_w, name_size = 0.299, 0.39, 30
local label_x, label_w, label_size = 0.695, 0.21, 29
local no_faults_place = style.rect(0.30, 0.32, 0.61, 0.18)
local no_faults_size = 41

local function draw(view, operator, cmd)
  style.begin(operator)
  local status = view.status
  style.text(title_place, text.title, title_size)
  style.button(filter, status.faults_only and text.faults_only or text.all, style.tile, filter_size)
  if style.pressed(header) then cmd:send("set_status_filter", not status.faults_only) end
  -- Скрытая фильтром строка не выбирается.
  local row = style.row_pressed(#view.breaker.condition)
  if row and not (status.faults_only and view.breaker.condition[row] == "fixed") then cmd:send("status_select", row) end
  style.fill(rule, style.selected)
  style.fill(lamp_strip, style.tile, lamp_strip_radius)
  local all_fixed = true
  for i, condition in ipairs(view.breaker.condition) do
    local fixed = condition == "fixed"
    all_fixed = all_fixed and fixed
    if not (status.faults_only and fixed) then
      local r = style.rows[i]
      style.fill(style.rect(lamp_x, r.y + r.h * 0.5 - lamp_half_h, lamp_w, lamp_h), fixed and style.mint or fault_lamp, lamp_radius)
      style.fill(style.rect(tile_x, r.y, tile_w, r.h), status.module == i and style.selected or style.tile, tile_radius)
      style.text(style.rect(name_x, r.y, name_w, r.h), names[i], name_size)
      style.text(style.rect(label_x, r.y, label_w, r.h), labels[condition], label_size, tints[condition], "right")
    end
  end
  if status.faults_only and all_fixed then
    style.text(no_faults_place, text.no_faults, no_faults_size, style.mint)
  end
  style.finish()
end

return draw
