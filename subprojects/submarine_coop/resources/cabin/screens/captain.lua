-- Пульт капитана: тот же экран у оператора (на весь вьюпорт) и на посту в отсеке для прохожих. Раскладка — данные
-- layouts/captain.tavl (cabin.layout()), геометрия сонаров — одна реализация в C++ (cabin.sonar_*), картинки сонаров
-- рисует лодка (cabin.sonar_image). Жест оператора (нажатие на плане, рычаги) живёт в таблице operator.
--
-- Координаты — доли пульта (x — ширины, y — высоты), размеры шрифтов, скругления и толщины — пиксели пульта высотой
-- 240 (см. style). Здесь — оформление; где стоят сонары, рычаги, тумблеры и клавиши, задаёт captain.tavl.
local style = require("screens/style")
local L = cabin.layout()
local plan_area, plan_opening = L.sonar.plan.area, L.sonar.plan.opening
local profile_area, profile_opening = L.sonar.profile.area, L.sonar.profile.opening
local R = style.rect
local face = style.face

-- Строки пульта (позже — ключи локализации). На индикаторах строка не длиннее их гнёзд (см. lcd).
local text = {
  sonar_passive = "PASS", sonar_active = "ACT", manual = "MAN", automatic = "AUTO",
  actual = "ACTUAL", set = "SET", forward = "FWD", vertical = "VTL", x = "X", z = "Z", depth = "DEPTH", lift = "LIFT",
  sonar_scale = "SONAR SCALE", range = "%.0f m", plan = "PLAN VIEW", profile = "PROFILE VIEW",
  heave_to = "HEAVETO", cruise = "CRUISE", periscope = "PERISCOPE", radio = "RADIO", port = "PORT",
  dock = "DOCK", undock = "UNDOCK", astern = "ASTERN", ahead = "AHEAD", thrust = "%+.0f%%",
  exit = "EXIT  ESC / S", open = "OPEN  E",
  -- Режим руля на индикаторе над CRUISE (6 гнёзд).
  mode = { error = "ERROR", holding = "STILL", cruising = "CRUISE", drift = "DRIFT", manual = "MANUAL" },
  -- Стыковка на индикаторе над DOCK (6 гнёзд); иначе — расстояние.
  docking = { berthed = "LATCH", ready = "READY", capturing = "CPTR", align = "ALIGN", slow_down = "SLOW" },
  -- Подписи на стекле сонаров.
  offsets = "%s  X %+.1f  Z %+.1f m", mark = "MARK", port_mark = "PORT", target = "SET",
  release = "RELEASE TO SET", hold = "HOLD TO SET", preview = "PREVIEW", course = "%s  %03d",
  depth_mark = "MARK %.1f m", depth_set = "DEPTH SET %.1f m", lift_state = "%s %.0f%%",
  rise = "RISE", dive = "DIVE",
}

-- Цвета.
local console_face = 0x10110c  -- лицевая панель пульта
local engraved_ink = 0xe2d9b8  -- гравировка подписей
local phosphor = 0x9cd4a6      -- подсказки на стекле сонара
local autopilot_ink = 0x8ed9ff -- всё, что задал автопилот
-- Цвета шейдера сонара, в том же пространстве, что цвета вершин экрана: превью курса рисуется ими поверх картинки.
local sonar_phosphor, sonar_amber = 0x6ee687, 0xf0852e

local engraved_size = 6 -- кегль гравировки подписей и клавиш
local engraved_padding = 1

-- Клавиша: тень под корпусом (сдвинута вниз и выше корпуса), корпус, утопленная середина, блик по верхней кромке,
-- гравировка с тенью.
local key_style = {
  shadow = 0x050706, shadow_drop = .003, shadow_grow = .005,
  body = 0x41443a, body_selected = 0x56665a, radius = 3,
  well = 0x242821, well_selected = 0x303e32, well_radius = 2,
  well_x = .002, well_top = .004, well_narrow = .004, well_short = .009, -- отступы середины от краёв корпуса
  highlight = 0x686a57, highlight_inset = .004, highlight_weight = 1,
  engraving_shadow = 0x0d100a, engraving_drop = .004, padding = 2,
}

-- Тумблер: подложка ниже подписей, подписи положений по краям, лампа каждого положения (ободок и стекло, горит
-- выбранная), ось с рукояткой, отклонённой в сторону выбранного положения.
local switch_style = {
  plate = 0x070a08, plate_top = .025, plate_short = .015, plate_radius = 4,
  label_size = 5, label_w = .047, label_h = .036, left_label_x = -.004, right_label_x = .043, -- x правой — от правого края
  lamp_x = .017, lamp_y = .047, -- от левого / правого края и верха тумблера
  rim_radius = 3.4, left_rim = 0x3d4e3e, right_rim = 0x665642,
  glass_radius = 2.1, left_on = 0x82e190, left_off = 0x132016, right_on = 0xffa847, right_off = 0x2b1c0f,
  pivot_drop = .006, pivot_radius = 4.4, pivot = 0x424637, socket_radius = 3.1, socket = 0x0e120c,
  throw = .014, lift = .015, -- конец рукоятки от оси: вбок и вверх
  handle = 0xa19d86, handle_weight = 3, knob_radius = 2.5, knob = 0x6c6a57,
}

-- 14-сегментный индикатор: оправа, стекло со вставкой от краёв, блик под верхней кромкой, тусклые и горящие
-- сегменты. Кегль один на все индикаторы (гнездо ~0,0137 ширины пульта, точка места не занимает).
local lcd_style = {
  bezel = 0x090c07, bezel_radius = 2,
  glass = 0x4a6140, glass_radius = 1, glass_x = .003, glass_y = .005, glass_narrow = .006, glass_short = .010,
  glare = 0x637452, glare_x = .006, glare_y = .010, glare_weight = 1,
  size = 6.5, padding = 2, unlit = 0x3d5035, lit = 0x020602,
}

-- Подпись на стекле сонара: тёмная полупрозрачная плашка шириной в строку.
local readout_style = { size = 7, padding = 3, radius = 1, plate = { 0x06 / 255, 0x18 / 255, 0x12 / 255, 224 / 255 } }
-- Строки подписей внутри проёма сонара: отступ от верха/низа и от боков, высота строки.
local readout_rows = { inset_y = .014, inset_x = .011, row = .035 }

-- Рычаг тяги: дорожка, прорезь, риски шкалы (средняя светлее), ручка с тенью.
local thrust_style = {
  track = 0x242820, track_radius = 3, slot = 0x090c07, slot_weight = 5,
  ticks = { 0, .25, .5, .75, 1 }, tick_half = .018, tick = 0x666954, middle_tick = 0xb5ab79, tick_weight = 1,
  knob_half_x = .007, knob_half_y = .023, shadow = 0x0a100c, knob_radius = 2,
  knob_x = .0015, knob_narrow = .003, knob_short = .003, -- ручка внутри тени
  engaged = 0x9c926a, idle = 0x5c6d62,
}

-- Рычаг глубины: пунктир заданной глубины поперёк профиля, дорожка, прорезь, риски (у нейтрали длиннее), ручка.
local depth_style = {
  unpowered = 0x64736b, dashes = 30, dash_duty = .62, dash_weight = 1,
  track = 0x2a2e24, track_radius = 3, slot = 0x090c07, slot_weight = 4,
  tick_x = .003, tick = .004, neutral_tick = .007, tick_colour = 0x788671, tick_weight = 1,
  grip_shadow = 0x101611, shadow_x = .005, shadow_up = .009, shadow_narrow = .010, shadow_h = .021, shadow_radius = 2,
  grip_x = .007, grip_up = .008, grip_narrow = .014, grip_h = .015, grip_radius = 1,
  grip_line = 0x334137, grip_line_x = .010, grip_line_weight = 1,
}

-- Превью курса на плане: пунктир пеленга от корпуса и дуга от носа. Длины и радиус — в долях плана, доля штриха в
-- шаге, дуга рисуется отрезками не длиннее arc_step радиан; толщина — как у картинки сонара в 512 текселей.
local preview_style = {
  weight = 2.1, texels = 512,
  bearing_length = .23, bearing_dash = .034, bearing_duty = .57,
  arc_radius = .145, arc_dash = .21, arc_step = .035, arc_duty = .60,
}

-- Рамка сонара: внешняя оправа (вынос по x — sonar_frame_overhang раскладки), средняя и внутренняя, винты по углам
-- со шлицем, фон без картинки, внутренняя кромка (верх, низ, лево, право) поверх картинки.
local sonar_frame = {
  outer = 0x2b2e25, outer_y = .022, outer_h = .044, outer_radius = 8,
  middle = 0x10140e, middle_x = .014, middle_w = .028, middle_y = .017, middle_h = .034, middle_radius = 6,
  inner = 0x040a07, inner_x = .007, inner_w = .014, inner_y = .009, inner_h = .018, inner_radius = 4,
  screw_x = .010, screw_y = .012, screw_radius = 1.9, screw = 0x545647, slot = .003, slot_colour = 0x121510, slot_weight = 1,
  empty = 0x03100a,
  lip_top = 0x1e231a, lip_bottom = 0x292c22, lip_left = 0x101810, lip_right = 0x181f16,
}

-- Верхний ряд: индикаторы и подписи под ними. Ширина индикатора — под его гнёзда: курс — 7 (260/260), скорость —
-- 4 (+12.3), координата — 5 (-1234.5), глубина — 4.
local top_lcd_y, top_lcd_h = .013, .051
local top_label_y, top_label_h = .065, .036
local course_lcd = R(.141, top_lcd_y, .110, top_lcd_h)
local course_label_w = .060
local course_actual_x, course_set_x = -.002, .058 -- подписи: от левого края / до правого края индикатора
local metrics = {
  { x = .258, w = .069, label = text.forward, slots = 4 },
  { x = .334, w = .069, label = text.vertical, slots = 4 },
  { x = .410, w = .083, label = text.x, slots = 5 },
  { x = .500, w = .083, label = text.z, slots = 5 },
  { x = .590, w = .069, label = text.depth, slots = 4 },
}
local scale_caption = R(.670, .009, .309, .031) -- над клавишами масштаба
local scale_caption_size, scale_caption_padding = 7, 4
-- Подписи под сонарами и над рычагом глубины.
local caption_y, caption_h = .836, .036
local depth_caption = R(.935, caption_y, .065, caption_h)

-- Нижний ряд: индикаторы над клавишами CRUISE и DOCK (той же высоты, что верхние, 6 гнёзд), подсказка входа и
-- выхода, подписи рычага тяги.
local bottom_lcd_y = .875
local bottom_slots = 6
local hint = R(.358, .889, .097, .040)
local thrust_label_y, thrust_label_h = .889, .037
local astern = R(.477, thrust_label_y, .072, thrust_label_h)
local thrust_end_w = .072                        -- ширина подписей ASTERN / AHEAD
local thrust_value_half, thrust_value_w = .045, .090 -- процент тяги по центру рычага

local lever_dead_zone = .025 -- у нейтрали рычаг стоит в нуле
local turn = 2 * math.pi

local function clamp(value, low, high) return math.min(math.max(value, low), high) end
local function lerp(a, b, t) return a + (b - a) * t end
-- IEEE remainder: x - n * y, n — ближайшее целое к x / y.
local function remainder(x, y)
  local n = x / y
  local whole = math.floor(n + 0.5)
  if whole - n == 0.5 and whole % 2 ~= 0 then whole = whole - 1 end
  return x - whole * y
end
local function inside(r, x, y) return x ~= nil and style.inside(r, x, y) end

-- Гравированная подпись.
local function engraved(r, label, align, colour)
  style.text(r, label, engraved_size, colour or engraved_ink, align or "centre", engraved_padding, face.engraved)
end

-- Клавиша с гравировкой; selected — подсвеченная.
local function key(r, label, selected)
  local s = key_style
  style.fill(R(r.x, r.y + s.shadow_drop, r.w, r.h + s.shadow_grow), s.shadow, s.radius)
  style.fill(r, selected and s.body_selected or s.body, s.radius)
  style.fill(R(r.x + s.well_x, r.y + s.well_top, r.w - s.well_narrow, r.h - s.well_short), selected and s.well_selected or s.well,
           s.well_radius)
  style.line(r.x + s.highlight_inset, r.y + s.highlight_inset, r.x + r.w - s.highlight_inset, r.y + s.highlight_inset,
           s.highlight, s.highlight_weight)
  style.text(R(r.x, r.y + s.engraving_drop, r.w, r.h), label, engraved_size, s.engraving_shadow, "centre", s.padding,
           face.engraved)
  style.text(r, label, engraved_size, engraved_ink, "centre", s.padding, face.engraved)
end

-- Тумблер на два положения с лампами; right — правое положение.
local function switch(sw, left_label, right_label, right)
  local s = switch_style
  local axis_x = sw.x + sw.w * .5
  local left_x, lamp_y = sw.x + s.lamp_x, sw.y + s.lamp_y
  local right_x = sw.x + sw.w - s.lamp_x
  style.fill(R(sw.x, sw.y + s.plate_top, sw.w, sw.h - s.plate_short), s.plate, s.plate_radius)
  style.text(R(sw.x + s.left_label_x, sw.y, s.label_w, s.label_h), left_label, s.label_size, engraved_ink, "centre",
           engraved_padding, face.engraved)
  style.text(R(sw.x + sw.w - s.right_label_x, sw.y, s.label_w, s.label_h), right_label, s.label_size, engraved_ink, "centre",
           engraved_padding, face.engraved)
  style.disc(left_x, lamp_y, s.rim_radius, s.left_rim)
  style.disc(right_x, lamp_y, s.rim_radius, s.right_rim)
  style.disc(left_x, lamp_y, s.glass_radius, right and s.left_off or s.left_on)
  style.disc(right_x, lamp_y, s.glass_radius, right and s.right_on or s.right_off)
  local pivot_x, pivot_y = axis_x, lamp_y + s.pivot_drop
  local handle_x, handle_y = pivot_x + (right and s.throw or -s.throw), pivot_y - s.lift
  style.disc(pivot_x, pivot_y, s.pivot_radius, s.pivot)
  style.disc(pivot_x, pivot_y, s.socket_radius, s.socket)
  style.line(pivot_x, pivot_y, handle_x, handle_y, s.handle, s.handle_weight)
  style.disc(handle_x, handle_y, s.knob_radius, s.knob)
end

-- 14-сегментный индикатор с жёстким числом гнёзд, как у прибора: в каждом гнезде тускло горят все сегменты и точка
-- ('~' в DSEG14 зажигает все четырнадцать, '.' нулевой ширины ложится в точку предыдущего гнезда), значение прижато
-- вправо, пустое гнездо — '!' (шириной цифры). Кегль не ужимается; ширину индикатора подбирают под его гнёзда.
-- Значение длиннее гнёзд — дефект вызова: надпись сокращают, число проходит через number.
local function positions(value) return #(value:gsub("%.", "")) end

local function lcd(screen, value, slots)
  local s = lcd_style
  local used = positions(value)
  if used > slots then error(string.format("captain console: '%s' takes %d slots of %d", value, used, slots), 2) end
  style.fill(screen, s.bezel, s.bezel_radius)
  style.fill(R(screen.x + s.glass_x, screen.y + s.glass_y, screen.w - s.glass_narrow, screen.h - s.glass_short), s.glass,
           s.glass_radius)
  style.line(screen.x + s.glare_x, screen.y + s.glare_y, screen.x + screen.w - s.glare_x, screen.y + s.glare_y, s.glare,
           s.glare_weight)
  local lit = string.rep("!", slots - used) .. (value:gsub(" ", "!"))
  style.text(screen, string.rep("~.", slots), s.size, s.unlit, "centre", s.padding, face.segments)
  style.text(screen, lit, s.size, s.lit, "centre", s.padding, face.segments)
end

-- Число для индикатора: не помещается в гнёзда — прочерки во всех, как у прибора за пределом шкалы.
local function number(format, value, slots)
  local shown = string.format(format, value)
  if positions(shown) > slots then return string.rep("-", slots) end
  return shown
end

-- Подпись на стекле сонара: плашка шириной в строку, чтобы картинка оставалась видна вокруг.
local function readout(area, value, paint, align)
  local s = readout_style
  local w = style.size()
  local width = (style.text_width(value, s.size, face.readout) + 2 * s.padding) * style.scale() / w
  local plate = R(area.x, area.y, math.min(area.w, width), area.h)
  if align == "right" then plate.x = area.x + area.w - plate.w end
  style.fill(plate, s.plate, s.radius)
  style.text(plate, value, s.size, paint, "centre", s.padding, face.readout)
end

local function thrust_lever(value, engaged)
  local s = thrust_style
  local track = L.thrust
  style.fill(track, s.track, s.track_radius)
  local y = track.y + track.h * .5
  local start_x, end_x = track.x, track.x + track.w
  style.line(start_x, y, end_x, y, s.slot, s.slot_weight)
  for _, fraction in ipairs(s.ticks) do
    local x = start_x + (end_x - start_x) * fraction
    style.line(x, y - s.tick_half, x, y + s.tick_half, fraction == .5 and s.middle_tick or s.tick, s.tick_weight)
  end
  local x = start_x + (end_x - start_x) * (.5 + value * .5)
  local half_x, half_y = s.knob_half_x, s.knob_half_y
  style.fill(R(x - half_x, y - half_y, 2 * half_x, 2 * half_y), s.shadow, s.knob_radius)
  style.fill(R(x - half_x + s.knob_x, y - half_y, 2 * half_x - s.knob_narrow, 2 * half_y - s.knob_short),
           engaged and s.engaged or s.idle, s.knob_radius)
end

local function depth_control(view)
  local s = depth_style
  local helm = view.helm
  local track = L.depth_track
  local neutral = cabin.manual_lift_y(0)
  local y
  if helm.automatic then
    local _, v = cabin.sonar_point("profile", helm.target.x, helm.target.y, helm.target.z)
    y = v
  else
    y = cabin.manual_lift_y(helm.vertical)
  end
  local colour = not (view.power.engines and view.power.reactor) and s.unpowered or helm.automatic and autopilot_ink or engraved_ink
  local opening = profile_opening
  if y >= opening.y and y <= opening.y + opening.h then
    local pitch = opening.w / s.dashes
    for i = 0, s.dashes - 1 do
      local x = opening.x + i * pitch
      style.line(x, y, x + pitch * s.dash_duty, y, colour, s.dash_weight)
    end
  end
  style.fill(L.depth_control, s.track, s.track_radius)
  local x = track.x + track.w * .5
  local bottom = track.y + track.h
  style.line(x, track.y, x, bottom, s.slot, s.slot_weight)
  for _, tick in ipairs({ track.y, lerp(track.y, neutral, .5), neutral, lerp(neutral, bottom, .5), bottom }) do
    local length = tick == neutral and s.neutral_tick or s.tick
    style.line(track.x + s.tick_x, tick, track.x + s.tick_x + length, tick, s.tick_colour, s.tick_weight)
  end
  local grip = clamp(y, track.y, bottom)
  style.fill(R(track.x + s.shadow_x, grip - s.shadow_up, track.w - s.shadow_narrow, s.shadow_h), s.grip_shadow, s.shadow_radius)
  style.fill(R(track.x + s.grip_x, grip - s.grip_up, track.w - s.grip_narrow, s.grip_h), colour, s.grip_radius)
  style.line(track.x + s.grip_line_x, grip, track.x + track.w - s.grip_line_x, grip, s.grip_line, s.grip_line_weight)
end

-- Жест: курс нажатия в процессе или курс под курсором; вне плана превью нет.
local function preview(view, operator, x, y)
  if not inside(plan_opening, x, y) then return nil end
  if operator.press then return operator.press.course end
  return cabin.sonar_course(x, y)
end

-- Отпускание задаст курс, а не метку: нажатие держали достаточно тиков. Отпускание придёт в следующем тике.
local function course_ready(view, operator)
  return operator.press ~= nil and view.tick - operator.press.tick + 1 >= L.course_hold_ticks
end

-- Превью курса поверх картинки сонара в каждом кадре, янтарное, когда отпускание задаст курс.
local function course_preview(view, operator, x, y)
  local course = preview(view, operator, x, y)
  if not course then return end
  local s = preview_style
  local motion = view.motion
  local angle = remainder(course - motion.heading, turn)
  local area = plan_area
  local ox, oy = cabin.sonar_point("plan", motion.position.x, motion.position.y, motion.position.z)
  ox, oy = (ox - area.x) / area.w, (oy - area.y) / area.h
  local function at(bearing, distance)
    return area.x + area.w * (ox + distance * math.sin(bearing)), area.y + area.h * (oy - distance * math.cos(bearing))
  end
  local paint = course_ready(view, operator) and sonar_amber or sonar_phosphor
  local _, h = style.size()
  local weight = s.weight * area.h * h / s.texels / style.scale()
  local start = 0
  while start < s.bearing_length do
    local x1, y1 = at(angle, start)
    local x2, y2 = at(angle, math.min(start + s.bearing_duty * s.bearing_dash, s.bearing_length))
    style.line(x1, y1, x2, y2, paint, weight)
    start = start + s.bearing_dash
  end
  local span = math.abs(angle)
  local side = angle < 0 and -1 or 1
  start = 0
  while start < span do
    local finish = math.min(start + s.arc_duty * s.arc_dash, span)
    local pieces = math.max(1, math.ceil((finish - start) / s.arc_step))
    for i = 0, pieces - 1 do
      local x1, y1 = at(side * lerp(start, finish, i / pieces), s.arc_radius)
      local x2, y2 = at(side * lerp(start, finish, (i + 1) / pieces), s.arc_radius)
      style.line(x1, y1, x2, y2, paint, weight)
    end
    start = start + s.arc_dash
  end
end

local function offsets(label, position, motion)
  local dx, dz = cabin.plan_offset(position.x, position.y, position.z)
  return string.format(text.offsets, label, dx, dz)
end

-- operator == nil — прохожий: без превью курса, которое принадлежит жесту оператора.
local function sonar_plot(view, operator, which, x, y)
  local f = sonar_frame
  local plan = which == "plan"
  local area = plan and plan_area or profile_area
  local opening = plan and plan_opening or profile_opening
  local helm = view.helm
  local overhang = L.sonar_frame_overhang
  style.fill(R(area.x - overhang, area.y - f.outer_y, area.w + 2 * overhang, area.h + f.outer_h), f.outer, f.outer_radius)
  style.fill(R(area.x - f.middle_x, area.y - f.middle_y, area.w + f.middle_w, area.h + f.middle_h), f.middle, f.middle_radius)
  style.fill(R(area.x - f.inner_x, area.y - f.inner_y, area.w + f.inner_w, area.h + f.inner_h), f.inner, f.inner_radius)
  for _, sx in ipairs({ area.x - f.screw_x, area.x + area.w + f.screw_x }) do
    for _, sy in ipairs({ area.y - f.screw_y, area.y + area.h + f.screw_y }) do
      style.disc(sx, sy, f.screw_radius, f.screw)
      style.line(sx - f.slot, sy + f.slot, sx + f.slot, sy - f.slot, f.slot_colour, f.slot_weight)
    end
  end
  local image = cabin.sonar_image(which)
  if image then style.image(area, image) else style.fill(area, f.empty) end
  if plan and operator then course_preview(view, operator, x, y) end
  -- Внутренняя рамка лежит перед картинкой и срезает крайние тексели.
  local lip = L.sonar_rim
  local face_h = lip * L.aspect
  style.fill(R(area.x - lip, area.y - face_h, area.w + 2 * lip, 2 * face_h), f.lip_top)
  style.fill(R(area.x - lip, area.y + area.h - face_h, area.w + 2 * lip, 2 * face_h), f.lip_bottom)
  style.fill(R(area.x - lip, opening.y, 2 * lip, opening.h), f.lip_left)
  style.fill(R(opening.x + opening.w, opening.y, 2 * lip, opening.h), f.lip_right)
  local top = opening.y + readout_rows.inset_y
  local bottom = opening.y + opening.h - readout_rows.inset_y
  local left = opening.x + readout_rows.inset_x
  local right = opening.x + opening.w - readout_rows.inset_x
  local row = readout_rows.row
  local sonar = view.sonar
  if plan then
    if sonar.mark then
      local label = sonar.mark.name == "PORT" and text.port_mark or text.mark
      readout(R(left, bottom - 2 * row, right - left, row), offsets(label, sonar.mark.position, view.motion), style.amber, "left")
    end
    if helm.automatic then
      readout(R(left, bottom - row, right - left, row), offsets(text.target, helm.target, view.motion), autopilot_ink, "left")
    end
    local course = operator and preview(view, operator, x, y)
    if course then
      local ready = course_ready(view, operator)
      local message = ready and text.release or operator.press and text.hold or text.preview
      readout(R(left, top, right - left, row), string.format(text.course, message, cabin.degrees(course)),
              ready and style.amber or phosphor, "right")
    end
  else
    depth_control(view)
    if sonar.target_y then
      readout(R(left, top, right - left, row), string.format(text.depth_mark, -sonar.target_y), style.amber, "right")
    end
    local lift = helm.vertical
    local depth_label
    if helm.automatic then
      depth_label = string.format(text.depth_set, -helm.target.y)
    else
      depth_label = string.format(text.lift_state, lift > 0 and text.rise or lift < 0 and text.dive or text.lift,
                                  math.abs(lift) * 100)
    end
    readout(R(left, top + row, right - left, row), depth_label, helm.automatic and autopilot_ink or engraved_ink, "right")
  end
end

local function lever(value)
  if math.abs(value) < lever_dead_zone then return 0 end
  return clamp(value, -1, 1)
end

-- Рычаг шлёт установку, только когда значение меняется.
local function drag(view, operator, cmd, x, y)
  local helm = view.helm
  if operator.dragging == "thrust" then
    local thrust = lever(2 * (x - L.thrust.x) / L.thrust.w - 1)
    if math.abs(thrust - helm.thrust) > 1e-6 then cmd:send("set_thrust", thrust) end
  end
  if operator.dragging ~= "vertical" then return end
  local track = L.depth_track
  local at = clamp(y, track.y, track.y + track.h)
  if helm.automatic then
    -- Глубина начала жеста держит цель на месте, пока лодка движется.
    local depth = operator.depth_origin + cabin.sonar_height_offset(at)
    if math.abs(depth - helm.target.y) > 1e-6 then cmd:send("set_depth", depth) end
  else
    local neutral = cabin.manual_lift_y(0)
    local span = at < neutral and neutral - track.y or track.y + track.h - neutral
    local vertical = lever((neutral - at) / span)
    if math.abs(vertical - helm.vertical) > 1e-6 then cmd:send("set_vertical", vertical) end
  end
end

-- Руки оператора в этом кадре: нажатие выбирает элемент, удержание тянет рычаг или держит нажатие на плане.
local function operate(view, operator, cmd, x, y)
  local helm = view.helm
  local sonar = view.sonar
  local powered = view.power.engines and view.power.reactor
  if style.press() then
    operator.press = nil
    operator.dragging = nil
    if inside(L.reset_thrust, x, y) then
      cmd:send("heave_to")
    elseif inside(L.auto_switch, x, y) then
      cmd:send("set_auto", not helm.automatic)
    elseif powered and inside(L.depth_control, x, y) then
      operator.dragging = "vertical"
      operator.depth_origin = view.motion.position.y
    elseif powered and not helm.automatic and inside(L.thrust, x, y) then
      operator.dragging = "thrust"
    end
    drag(view, operator, cmd, x, y)

    if inside(L.sonar_switch, x, y) then
      cmd:send("set_sonar", not sonar.active)
    elseif inside(L.forward_scope, x, y) then
      cmd:send("optics_open", 1)
    elseif inside(plan_opening, x, y) then
      local tx, ty, tz = cabin.sonar_position("plan", x, y)
      operator.press = { target = { tx, ty, tz }, course = cabin.sonar_course(x, y), tick = view.tick }
    elseif inside(profile_opening, x, y) then
      local _, depth = cabin.sonar_position("profile", x, y)
      cmd:send("mark_depth", depth)
    elseif inside(L.radio_target, x, y) and view.radio.mark then
      cmd:send("take_radio_mark")
    elseif inside(L.cruise, x, y) and helm.automatic and powered then
      cmd:send("cruise")
    else
      for i, button in ipairs(L.range_buttons) do
        if inside(button, x, y) then
          cmd:send("sonar_scale", i)
          break
        end
      end
    end
    if inside(L.port_mark, x, y) then cmd:send("dock_port") end
    if inside(L.dock, x, y) then
      local docking = view.airlock.docking
      cmd:send("set_berth", not (docking ~= nil and docking.status == "berthed"))
    end
  elseif operator.dragging then
    drag(view, operator, cmd, x, y)
  end
  local press = operator.press
  if press then
    if not inside(plan_opening, x, y) then
      operator.press = nil
    elseif not style.down() then
      if view.tick - press.tick < L.course_hold_ticks then
        cmd:send("mark_plan", press.target[1], press.target[2], press.target[3])
      else
        cmd:send("set_course", press.course)
      end
      operator.press = nil
    end
  end
  if not style.down() then operator.dragging = nil end
end

local function draw(view, operator, cmd)
  style.begin(operator, false)
  local x, y = style.cursor()
  if operator then operate(view, operator, cmd, x, y) end
  local helm = view.helm
  local powered = view.power.engines and view.power.reactor
  local motion = view.motion
  local sonar = view.sonar
  style.fill(R(0, 0, 1, 1), console_face)

  switch(L.sonar_switch, text.sonar_passive, text.sonar_active, sonar.active)
  local course = course_lcd
  lcd(course, string.format("%03d/%03d", cabin.degrees(motion.heading), cabin.degrees(helm.ordered_course)), 7)
  engraved(R(course.x + course_actual_x, top_label_y, course_label_w, top_label_h), text.actual)
  engraved(R(course.x + course.w - course_set_x, top_label_y, course_label_w, top_label_h), text.set)
  local formats = { "%+.1f", "%+.1f", "%.1f", "%.1f", "%.1f" }
  local values = { motion.forward_speed, motion.vertical_speed, motion.position.x, motion.position.z, -motion.position.y }
  for i, metric in ipairs(metrics) do
    lcd(R(metric.x, top_lcd_y, metric.w, top_lcd_h), number(formats[i], values[i], metric.slots), metric.slots)
    engraved(R(metric.x, top_label_y, metric.w, top_label_h), metric.label)
  end
  style.text(scale_caption, text.sonar_scale, scale_caption_size, engraved_ink, "centre", scale_caption_padding, face.engraved)
  for i, range in ipairs(sonar.ranges) do
    key(L.range_buttons[i], string.format(text.range, range), sonar.scale == i)
  end

  sonar_plot(view, operator, "plan", x, y)
  sonar_plot(view, operator, "profile", x, y)
  engraved(R(L.sonar_plan.x, caption_y, L.sonar_plan.w, caption_h), text.plan)
  engraved(R(L.sonar_profile.x, caption_y, L.sonar_profile.w, caption_h), text.profile)
  engraved(depth_caption, helm.automatic and text.depth or text.lift)

  switch(L.auto_switch, text.manual, text.automatic, helm.automatic)
  key(L.reset_thrust, text.heave_to)
  local modes = text.mode
  local mode = not powered and modes.error or helm.mode == "holding" and modes.holding or helm.mode == "cruising" and modes.cruising
               or helm.coast and modes.drift or modes.manual
  lcd(R(L.cruise.x, bottom_lcd_y, L.cruise.w, top_lcd_h), mode, bottom_slots)
  key(L.cruise, text.cruise, sonar.destination and helm.automatic and powered)
  if operator then
    engraved(hint, text.exit)
  elseif view.crew.aimed_at == "captain" then
    engraved(hint, text.open, nil, phosphor)
  end
  key(L.forward_scope, text.periscope)
  if view.radio.mark then key(L.radio_target, text.radio) end

  local docking = view.airlock.docking
  if docking then
    local latched = docking.status == "berthed"
    local ready = docking.status == "ready"
    key(L.port_mark, text.port)
    key(L.dock, latched and text.undock or text.dock, latched or ready)
    local label = text.docking[docking.status] or number("%.1f", docking.distance, bottom_slots)
    lcd(R(L.dock.x, bottom_lcd_y, L.dock.w, top_lcd_h), label, bottom_slots)
  end

  thrust_lever(helm.command_thrust, not helm.automatic and powered)
  engraved(astern, text.astern, "left")
  engraved(R(L.thrust.x + L.thrust.w * .5 - thrust_value_half, thrust_label_y, thrust_value_w, thrust_label_h),
           string.format(text.thrust, helm.command_thrust * 100))
  engraved(R(L.thrust.x + L.thrust.w - thrust_end_w, thrust_label_y, thrust_end_w, thrust_label_h), text.ahead, "right")
  style.finish()
end

return draw
