-- Пост двигателей: питание и его отключение.
local kit = require("screens/kit")
local switch = kit.rect(0.10, 0.68, 0.80, 0.22)

local function draw(view, operator, cmd)
  kit.begin(operator)
  local powered = view.power.engines
  kit.title("PROPULSION")
  kit.text(kit.rect(0.10, 0.27, 0.80, 0.14), powered and "ENGINES ONLINE" or "ENGINES OFFLINE", 33,
           powered and kit.mint or kit.amber)
  if kit.button(switch, powered and "CUT POWER" or "RESTORE POWER", powered and 0x713d2b or kit.selected, 35) then
    cmd:send("set_engines", not powered)
  end
  kit.finish()
end

return draw
