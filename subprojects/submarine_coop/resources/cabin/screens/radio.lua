-- Радио: контакты с расстоянием, выбранная строка и отправка метки капитану.
local kit = require("screens/kit")

-- Строки экрана (позже — ключи локализации).
local text = { title = "RADIO", no_signal = "NO SIGNAL", mark = "MARK SIGNAL", sent = "MARK SENT", range = "%.0f m" }

local no_signal_place = kit.rect(0.075, 0.35, 0.85, 0.18)
local no_signal_size = 34 -- кегль, px
-- В строке контакта: имя слева, расстояние справа (x и ширина; y и высота — у строки).
local name_x, name_w, name_size = 0.104, 0.46, 30
local range_x, range_w, range_size = 0.61, 0.275, 29
local row_radius = 4 -- скругление строки и кнопки, px
local send = kit.rect(0.07, 0.86, 0.86, 0.109) -- кнопка отправки метки
local send_size = 27
-- Отправить метку можно нажатием в любом месте нижней полосы, даже без сигнала.
local send_strip = kit.rect(0, 0.86, 1, 0.14)

local function draw(view, operator, cmd)
  kit.begin(operator)
  local radio = view.radio
  kit.title(text.title)
  -- Выбираются только показанные контакты: без сигнала строк нет.
  local row = radio.signal and kit.row_pressed(#radio.contacts)
  if row then cmd:send("radio_select", row) end
  if kit.pressed(send_strip) then cmd:send("radio_send") end
  if not radio.signal then
    kit.text(no_signal_place, text.no_signal, no_signal_size, kit.dim)
  else
    for i, contact in ipairs(radio.contacts) do
      local r = kit.rows[i]
      kit.fill(r, radio.selected == i and kit.selected or kit.tile, row_radius)
      kit.text(kit.rect(name_x, r.y, name_w, r.h), contact.name, name_size)
      kit.text(kit.rect(range_x, r.y, range_w, r.h), string.format(text.range, contact.range), range_size, kit.dim, "right")
    end
    local sent = radio.contacts[radio.selected].marked
    kit.fill(send, kit.selected, row_radius)
    kit.text(send, sent and text.sent or text.mark, send_size, kit.ink, "centre")
  end
  kit.finish()
end

return draw
