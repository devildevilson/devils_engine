-- Табличка над люком шлюза, стекло без рамки: лампа зелёная, когда люк открыт полностью. Фокуса у поста нет.
local kit = require("screens/kit")

-- Строки экрана (позже — ключи локализации).
local text = { name = "AIRLOCK" }

local name_place = kit.rect(0.10, 0.16, 0.61, 0.68)
local name_size = 48           -- кегль, px
local engraved_ink = 0xe2d9b8  -- гравировка таблички
local lamp_x, lamp_y = 0.85, 0.5
local lamp_radius = 27         -- px

local function draw(view, operator, cmd)
  kit.begin(operator, false)
  kit.text(name_place, text.name, name_size, engraved_ink, "centre")
  kit.disc(lamp_x, lamp_y, lamp_radius, view.airlock.hatch_opening == 1 and kit.mint or kit.amber)
  kit.finish()
end

return draw
