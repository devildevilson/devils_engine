-- Пост двигателей: питание и его отключение.
local kit = require("screens/kit")

-- Строки экрана (позже — ключи локализации).
local text = {
  title = "PROPULSION",
  online = "ENGINES ONLINE", offline = "ENGINES OFFLINE",
  cut = "CUT POWER", restore = "RESTORE POWER",
}

local state_place = kit.rect(0.10, 0.27, 0.80, 0.14) -- строка состояния под заголовком
local state_size = 33                                -- кегль, px
local switch = kit.rect(0.10, 0.68, 0.80, 0.22)      -- кнопка питания
local switch_size = 35
local cut_colour = 0x713d2b                          -- кнопка, которая выключит двигатели

local function draw(view, operator, cmd)
  kit.begin(operator)
  local powered = view.power.engines
  kit.title(text.title)
  kit.text(state_place, powered and text.online or text.offline, state_size, powered and kit.mint or kit.amber)
  if kit.button(switch, powered and text.cut or text.restore, powered and cut_colour or kit.selected, switch_size) then
    cmd:send("set_engines", not powered)
  end
  kit.finish()
end

return draw
