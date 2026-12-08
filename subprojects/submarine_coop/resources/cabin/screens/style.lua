-- Общее для экранов постов: цвета 0xRRGGBB, прямоугольники в долях окна {x, y, w, h} и простые элементы.
-- Скрипт поста берёт его как `local style = require("screens/style")`: модуль исполняется один раз, в общем окружении
-- панелей, и отдаёт свою таблицу только для чтения.
--
-- Скрипт поста возвращает функцию draw(view, operator, cmd): она вызывается каждый кадр, в immediate-режиме. operator и cmd есть только
-- у того, кто стоит у поста (у прохожего nil). Между style.begin и style.finish всё рисуется в доли окна; размеры в
-- пикселях (шрифт, скругление, отступ) заданы для окна опорной высоты пакета панелей и масштабируются под настоящее.
local style = {}

function style.rect(x, y, w, h) return { x = x, y = y, w = w, h = h } end

-- Цвета экранов постов.
style.ink = 0xdceee6      -- основной текст
style.dim = 0x93acae      -- второстепенный текст
style.mint = 0x9de6c7     -- исправно, включено
style.amber = 0xf4c171    -- внимание; курсор оператора
style.panel = 0x101d24    -- фон поста
style.tile = 0x1f353e     -- строка списка
style.selected = 0x355760 -- выбранная строка, кнопка, рамка поста у прохожего
style.focus = 0x558982    -- рамка поста, у которого стоит оператор

-- Шрифты экранов — ресурсы demiurg: хендл шрифта уходит в panel.text как face.
local function font(id)
  local handle = request(id)
  if handle == nil then error("screens/style: font '" .. id .. "' is not among the resources of the panels") end
  return handle
end
style.face = {
  serif = font("fonts/crimson.roman"),
  engraved = font("fonts/B612/B612-Regular"),
  segments = font("fonts/dseg14-classic/dseg14-classic-latin-400-normal"),
  readout = font("fonts/Share_Tech_Mono/ShareTechMono-Regular"),
}

-- Три строки списка, общие для статуса, радио и шкафа.
style.rows = { style.rect(0.07, 0.27, 0.86, 0.17), style.rect(0.07, 0.47, 0.86, 0.17), style.rect(0.07, 0.67, 0.86, 0.17) }

local text_padding = 4 -- отступ текста от края ячейки, px
local line_weight = 2  -- px

-- Рамка поста: цвет рамки во всё окно, поверх — фон поста с этим отступом от края.
local frame_all = style.rect(0, 0, 1, 1)
local frame_inside = style.rect(0.009, 0.012, 0.982, 0.976)

-- Заголовок поста и черта под ним.
local title_place = style.rect(0.065, 0.038, 0.87, 0.18)
local title_size = 48 -- кегль, px
local title_rule = style.rect(0.075, 0.222, 0.85, 0.006)

local button_radius = 4 -- скругление, px
local button_font_size = 27

-- Курсор оператора — крест: полудлина плеча в px, толщина горизонтальной планки в долях высоты окна, толщина
-- вертикальной в px (половина и целая — отдельно, как и рисуются).
local cursor_arm = 9
local cursor_bar_half, cursor_bar = 0.005, 0.010
local cursor_stem_half, cursor_stem = 1.2, 2.4

-- Действие оператора у пульта: хост связывает его с кнопкой указателя, клавишу задаёт раскладка ввода.
local click = "click"

-- Окно кадра в пикселях контекста и оператор поста (у прохожего nil).
local frame = { x = 0, y = 0, w = 1, h = 1, operator = nil }

function style.inside(r, x, y)
  return x >= r.x and x <= r.x + r.w and y >= r.y and y <= r.y + r.h
end

-- Рисует холст движка panel: прямоугольники в долях окна, пиксельные размеры (радиус, толщина, кегль, отступ) —
-- для окна высотой panel_height пакета панелей, холст сам масштабирует их под настоящее окно.

-- Рисунок окна выходит за его край только обрезанным.
function style.fill(r, colour, radius)
  panel.fill(r, colour, radius)
end

-- Текст вписывается в прямоугольник: size — желаемый кегль, face — style.face.
function style.text(r, value, size, colour, align, padding, face)
  panel.text(r, value, size, colour or style.ink, align or "left", padding or text_padding, face or style.face.serif)
end

-- Ширина строки при желаемом кегле, до вписывания.
function style.text_width(value, size, face)
  return panel.text_width(value, size, face or style.face.serif)
end

-- Линия между точками в долях окна.
function style.line(x1, y1, x2, y2, colour, weight)
  panel.line(x1, y1, x2, y2, colour, weight or line_weight)
end

-- Круг с центром в долях окна.
function style.disc(x, y, radius, colour)
  panel.disc(x, y, radius, colour)
end

-- Картинка (номер текстуры, например cabin.sonar_image) на весь прямоугольник, без подкраски.
function style.image(r, texture)
  panel.image(r, texture)
end

-- Масштаб окна относительно опорной высоты и размер окна в пикселях.
function style.scale() return panel.scale() end
function style.size() return panel.size() end

-- Курсор оператора в долях окна (у прохожего nil).
function style.cursor()
  if frame.operator == nil then return nil end
  return panel.pointer()
end

-- Действие оператора: нажато в этом кадре / зажато.
function style.press()
  return frame.operator ~= nil and panel.pressed(click)
end
function style.down()
  return frame.operator ~= nil and panel.down(click)
end

-- Нажатие в этом кадре, начатое внутри r: только у оператора поста.
function style.pressed(r)
  return frame.operator ~= nil and panel.pressed(click, r)
end

-- Кнопка рисуется и сообщает о нажатии в этом кадре.
function style.button(r, label, colour, size)
  style.fill(r, colour or style.selected, button_radius)
  style.text(r, label, size or button_font_size, style.ink, "centre")
  return style.pressed(r)
end

function style.title(name)
  style.text(title_place, name, title_size)
  style.fill(title_rule, style.selected)
end

-- Начало кадра поста: окно и, если framed не false, рамка (у поста в фокусе светлее) и фон.
function style.begin(operator, framed)
  local bounds = nk.window.get_bounds()
  frame.x, frame.y, frame.w, frame.h = bounds[1], bounds[2], bounds[3], bounds[4]
  frame.operator = operator
  if framed == false then return end
  style.fill(frame_all, operator and style.focus or style.selected)
  style.fill(frame_inside, style.panel)
end

-- Конец кадра: курсор оператора поверх всего.
function style.finish()
  local cx, cy = style.cursor()
  if cx then
    local s = panel.scale()
    local x, y = cursor_arm * s / frame.w, cursor_arm * s / frame.h
    style.fill(style.rect(cx - x, cy - cursor_bar_half, x * 2, cursor_bar), style.amber)
    style.fill(style.rect(cx - cursor_stem_half * s / frame.w, cy - y, cursor_stem * s / frame.w, y * 2), style.amber)
  end
  frame.operator = nil
end

-- Номер строки, нажатой в этом кадре, или nil; count — сколько строк показано (по умолчанию все).
function style.row_pressed(count)
  for i = 1, count or #style.rows do
    if style.pressed(style.rows[i]) then return i end
  end
  return nil
end

return style
