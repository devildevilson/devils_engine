-- Общее для экранов постов: цвета 0xRRGGBB, прямоугольники в долях окна {x, y, w, h} и простые элементы.
-- Скрипт поста берёт его как `local kit = require("screens/kit")`: модуль исполняется один раз, в общем окружении
-- панелей, и отдаёт свою таблицу только для чтения.
--
-- Скрипт поста возвращает функцию draw(view, operator, cmd): она вызывается каждый кадр, в immediate-режиме. operator и cmd есть только
-- у того, кто стоит у поста (у прохожего nil). Между kit.begin и kit.finish всё рисуется в доли окна; размеры в
-- пикселях (шрифт, скругление, отступ) заданы для окна высотой canvas_height и масштабируются под настоящее.
local kit = {}

function kit.rect(x, y, w, h) return { x = x, y = y, w = w, h = h } end

-- Цвета экранов постов.
kit.ink = 0xdceee6      -- основной текст
kit.dim = 0x93acae      -- второстепенный текст
kit.mint = 0x9de6c7     -- исправно, включено
kit.amber = 0xf4c171    -- внимание; курсор оператора
kit.panel = 0x101d24    -- фон поста
kit.tile = 0x1f353e     -- строка списка
kit.selected = 0x355760 -- выбранная строка, кнопка, рамка поста у прохожего
kit.focus = 0x558982    -- рамка поста, у которого стоит оператор

-- Шрифты пакета по номеру (порядок задаёт C++). Позже — handle ресурса, который даст require от demiurg.
kit.face = { serif = 0, engraved = 1, segments = 2, readout = 3 } -- Crimson, B612, DSEG14, Share Tech Mono

-- Три строки списка, общие для статуса, радио и шкафа.
kit.rows = { kit.rect(0.07, 0.27, 0.86, 0.17), kit.rect(0.07, 0.47, 0.86, 0.17), kit.rect(0.07, 0.67, 0.86, 0.17) }

-- Размеры в пикселях заданы для окна этой высоты.
local canvas_height = 240
local text_padding = 4 -- отступ текста от края ячейки, px
local line_weight = 2  -- px

-- Рамка поста: цвет рамки во всё окно, поверх — фон поста с этим отступом от края.
local frame_all = kit.rect(0, 0, 1, 1)
local frame_inside = kit.rect(0.009, 0.012, 0.982, 0.976)

-- Заголовок поста и черта под ним.
local title_place = kit.rect(0.065, 0.038, 0.87, 0.18)
local title_size = 48 -- кегль, px
local title_rule = kit.rect(0.075, 0.222, 0.85, 0.006)

local button_radius = 4 -- скругление, px
local button_font_size = 27

-- Курсор оператора — крест: полудлина плеча в px, толщина горизонтальной планки в долях высоты окна, толщина
-- вертикальной в px (половина и целая — отдельно, как и рисуются).
local cursor_arm = 9
local cursor_bar_half, cursor_bar = 0.005, 0.010
local cursor_stem_half, cursor_stem = 1.2, 2.4

local frame = { x = 0, y = 0, w = 1, h = 1, scale = 1, operator = nil }

function kit.inside(r, x, y)
  return x >= r.x and x <= r.x + r.w and y >= r.y and y <= r.y + r.h
end

-- Прямоугольник в долях окна -> пиксели контекста.
function kit.pixels(r)
  return { frame.x + r.x * frame.w, frame.y + r.y * frame.h, r.w * frame.w, r.h * frame.h }
end

local function round(value) return math.floor(value + 0.5) end

-- Рисунок окна выходит за его край только обрезанным.
function kit.fill(r, colour, radius)
  local x = math.min(math.max(r.x, 0), 1)
  local y = math.min(math.max(r.y, 0), 1)
  local w = math.min(math.max(r.x + r.w, x), 1) - x
  local h = math.min(math.max(r.y + r.h, y), 1) - y
  if w > 0 and h > 0 then nk.canvas.fill_rect(kit.pixels(kit.rect(x, y, w, h)), (radius or 0) * frame.scale, colour) end
end

-- Текст вписывается в прямоугольник: size — желаемый кегль в пикселях окна высотой canvas_height, face — kit.face.
function kit.text(r, value, size, colour, align, padding, face)
  nk.text_box(kit.pixels(r), value, round(size * frame.scale), colour or kit.ink, align or "left",
              (padding or text_padding) * frame.scale, face or kit.face.serif)
end

-- Ширина строки в пикселях окна высотой canvas_height при желаемом кегле, до вписывания.
function kit.text_width(value, size, face)
  return nk.text_width(value, round(size * frame.scale), face or kit.face.serif) / frame.scale
end

-- Линия между точками в долях окна; weight — в пикселях окна высотой canvas_height.
function kit.line(x1, y1, x2, y2, colour, weight)
  nk.canvas.stroke_line(frame.x + x1 * frame.w, frame.y + y1 * frame.h, frame.x + x2 * frame.w, frame.y + y2 * frame.h,
                        (weight or line_weight) * frame.scale, colour)
end

-- Круг с центром в долях окна; radius — в пикселях окна высотой canvas_height.
function kit.disc(x, y, radius, colour)
  local r = radius * frame.scale
  local rx, ry = r / frame.w, r / frame.h
  nk.canvas.fill_circle(kit.pixels(kit.rect(x - rx, y - ry, rx * 2, ry * 2)), colour)
end

-- Картинка (номер текстуры, например cabin.sonar_image) на весь прямоугольник, без подкраски.
function kit.image(r, texture)
  nk.canvas.draw_image(kit.pixels(r), texture, 0xffffff)
end

-- Масштаб окна относительно высоты canvas_height и размер окна в пикселях.
function kit.scale() return frame.scale end
function kit.size() return frame.w, frame.h end

-- Курсор оператора в долях окна (у прохожего nil).
function kit.cursor()
  if frame.operator == nil then return nil end
  local mx, my = nk.input.mouse_position()
  return (mx - frame.x) / frame.w, (my - frame.y) / frame.h
end

-- Кнопка мыши оператора: нажата в этом кадре / зажата. Позже — действие libs/input по абстрактному id, а не кнопка
-- мыши, чтобы раскладку можно было менять.
function kit.press()
  return frame.operator ~= nil and nk.input.is_mouse_pressed(nk.buttons.left)
end
function kit.down()
  return frame.operator ~= nil and nk.input.is_mouse_down(nk.buttons.left)
end

-- Нажатие в этом кадре внутри r: только у оператора поста.
function kit.pressed(r)
  return frame.operator ~= nil and nk.input.is_mouse_pressed(nk.buttons.left) and
         nk.input.has_mouse_click_down_in_rect(nk.buttons.left, kit.pixels(r), true)
end

-- Кнопка рисуется и сообщает о нажатии в этом кадре.
function kit.button(r, label, colour, size)
  kit.fill(r, colour or kit.selected, button_radius)
  kit.text(r, label, size or button_font_size, kit.ink, "centre")
  return kit.pressed(r)
end

function kit.title(name)
  kit.text(title_place, name, title_size)
  kit.fill(title_rule, kit.selected)
end

-- Начало кадра поста: окно и, если framed не false, рамка (у поста в фокусе светлее) и фон.
function kit.begin(operator, framed)
  local bounds = nk.window.get_bounds()
  frame.x, frame.y, frame.w, frame.h = bounds[1], bounds[2], bounds[3], bounds[4]
  frame.scale = frame.h / canvas_height
  frame.operator = operator
  if framed == false then return end
  kit.fill(frame_all, operator and kit.focus or kit.selected)
  kit.fill(frame_inside, kit.panel)
end

-- Конец кадра: курсор оператора поверх всего.
function kit.finish()
  local cx, cy = kit.cursor()
  if cx then
    local s = frame.scale
    local x, y = cursor_arm * s / frame.w, cursor_arm * s / frame.h
    kit.fill(kit.rect(cx - x, cy - cursor_bar_half, x * 2, cursor_bar), kit.amber)
    kit.fill(kit.rect(cx - cursor_stem_half * s / frame.w, cy - y, cursor_stem * s / frame.w, y * 2), kit.amber)
  end
  frame.operator = nil
end

-- Номер строки, нажатой в этом кадре, или nil; count — сколько строк показано (по умолчанию все).
function kit.row_pressed(count)
  for i = 1, count or #kit.rows do
    if kit.pressed(kit.rows[i]) then return i end
  end
  return nil
end

return kit
