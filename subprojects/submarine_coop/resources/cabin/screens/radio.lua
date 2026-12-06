-- Радио: контакты с расстоянием, выбранная строка и отправка метки капитану.
local kit = require("screens/kit")
local send = kit.rect(0.07, 0.86, 0.86, 0.109)
-- Отправить метку можно нажатием в любом месте нижней полосы, даже без сигнала.
local send_strip = kit.rect(0, 0.86, 1, 0.14)

local function draw(view, operator, cmd)
  kit.begin(operator)
  local radio = view.radio
  kit.title("RADIO")
  local row = kit.row_pressed()
  if row then cmd:send("radio_select", row) end
  if kit.pressed(send_strip) then cmd:send("radio_send") end
  if not radio.signal then
    kit.text(kit.rect(0.075, 0.35, 0.85, 0.18), "NO SIGNAL", 34, kit.dim)
  else
    for i, contact in ipairs(radio.contacts) do
      local r = kit.rows[i]
      kit.fill(r, radio.selected == i and kit.selected or kit.tile, 4)
      kit.text(kit.rect(0.104, r.y, 0.46, r.h), contact.name, 30)
      kit.text(kit.rect(0.61, r.y, 0.275, r.h), string.format("%.0f m", contact.range), 29, kit.dim, "right")
    end
    local sent = radio.contacts[radio.selected].marked
    kit.fill(send, kit.selected, 4)
    kit.text(send, sent and "MARK SENT" or "MARK SIGNAL", 27, kit.ink, "centre")
  end
  kit.finish()
end

return draw
