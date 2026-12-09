-- Пост двигателей: питание и его отключение.
local style = require("screens/style")

-- Строки экрана (позже — ключи локализации).
local text = {
  title = "PROPULSION",
  online = "ENGINES ONLINE", offline = "ENGINES OFFLINE", no_plant = "PLANT OFFLINE",
  cut = "CUT POWER", restore = "RESTORE POWER",
}

local state_place = style.rect(0.10, 0.27, 0.80, 0.14) -- строка состояния под заголовком
local state_size = 33                                -- кегль, px
local switch = style.rect(0.10, 0.68, 0.80, 0.22)      -- кнопка питания
local switch_size = 35
local cut_colour = 0x713d2b                          -- кнопка, которая выключит двигатели

local function draw(view, operator, cmd)
  style.begin(operator)
  -- Переключатель — положение рубильника; без установки двигатели стоят при любом его положении.
  local powered = view.power.engines
  local running = powered and view.power.reactor
  local state = not view.power.reactor and text.no_plant or running and text.online or text.offline
  style.title(text.title)
  style.text(state_place, state, state_size, running and style.mint or style.amber)
  if style.button(switch, powered and text.cut or text.restore, powered and cut_colour or style.selected, switch_size) then
    cmd:send("set_engines", not powered)
  end
  style.finish()
end

return draw
