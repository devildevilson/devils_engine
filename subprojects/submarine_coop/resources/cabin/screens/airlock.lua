-- Табличка над люком шлюза, стекло без рамки: лампа зелёная, когда люк открыт полностью. Фокуса у поста нет.
local kit = require("screens/kit")

local engraved_ink = 0xe2d9b8

local function draw(view, operator, cmd)
  kit.begin(operator, false)
  kit.text(kit.rect(0.10, 0.16, 0.61, 0.68), "AIRLOCK", 48, engraved_ink, "centre")
  kit.disc(0.85, 0.5, 27, view.airlock.hatch_opening == 1 and kit.mint or kit.amber)
  kit.finish()
end

return draw
