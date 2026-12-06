-- Радио: контакты с расстоянием, выбранная строка и отправка метки капитану.
function draw(ui, view)
  local radio = view.radio
  kit.title(ui, "RADIO")
  if not radio.signal then
    kit.text(ui, kit.rect(0.075, 0.35, 0.85, 0.18), "NO SIGNAL", 34, kit.dim)
    return
  end
  for i, contact in ipairs(radio.contacts) do
    local row = kit.rows[i]
    kit.fill(ui, row, radio.selected == i and kit.selected or kit.tile, 4)
    kit.text(ui, kit.rect(0.104, row.y, 0.46, row.h), contact.name, 30)
    kit.text(ui, kit.rect(0.61, row.y, 0.275, row.h), string.format("%.0f m", contact.range), 29, kit.dim, "right")
  end
  local sent = radio.contacts[radio.selected].marked
  kit.button(ui, kit.rect(0.07, 0.86, 0.86, 0.109), sent and "MARK SENT" or "MARK SIGNAL")
end

function input(event, view, operator, cmd)
  if not event.primary then return end
  local row = kit.row_at(event.x, event.y)
  if row then cmd:send("radio_select", row) end
  if event.y > 0.86 then cmd:send("radio_send") end
end
