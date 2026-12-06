-- Пост двигателей: питание и его отключение.
local switch = kit.rect(0.10, 0.68, 0.80, 0.22)

function draw(ui, view)
  local powered = view.power.engines
  kit.title(ui, "PROPULSION")
  kit.text(ui, kit.rect(0.10, 0.27, 0.80, 0.14), powered and "ENGINES ONLINE" or "ENGINES OFFLINE", 33,
           powered and kit.mint or kit.amber)
  kit.button(ui, switch, powered and "CUT POWER" or "RESTORE POWER", powered and 0x713d2b or kit.selected, 35)
end

function input(event, view, operator, cmd)
  if event.primary and kit.inside(switch, event.x, event.y) then cmd:send("toggle_power") end
end
