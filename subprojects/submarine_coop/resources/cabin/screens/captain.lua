-- Пульт капитана: тот же экран у оператора (на весь вьюпорт) и на посту в отсеке для прохожих. Раскладка — данные
-- layouts/captain.tavl (cabin.layout()), геометрия сонаров — одна реализация в C++ (cabin.sonar_*), картинки сонаров
-- рисует лодка (cabin.sonar_image). Жест оператора (нажатие на плане, рычаги) живёт в таблице operator.
local kit = require("screens/kit")
local L = cabin.layout()
local plan_area, plan_opening = L.sonar.plan.area, L.sonar.plan.opening
local profile_area, profile_opening = L.sonar.profile.area, L.sonar.profile.opening

local phosphor = 0x9cd4a6
local autopilot_ink = 0x8ed9ff
local engraved_ink = 0xe2d9b8
-- Цвета шейдера сонара, в том же пространстве, что цвета вершин экрана.
local sonar_phosphor, sonar_amber = 0x6ee687, 0xf0852e
local key_font_size = 6
local face = { serif = 0, engraved = 1, segments = 2, readout = 3 }
local turn = 2 * math.pi
local R = kit.rect

local function clamp(value, low, high) return math.min(math.max(value, low), high) end
local function lerp(a, b, t) return a + (b - a) * t end
-- IEEE remainder: x - n * y, n — ближайшее целое к x / y.
local function remainder(x, y)
  local n = x / y
  local whole = math.floor(n + 0.5)
  if whole - n == 0.5 and whole % 2 ~= 0 then whole = whole - 1 end
  return x - whole * y
end
local function inside(r, x, y) return x ~= nil and kit.inside(r, x, y) end

-- Клавиша с гравировкой; selected — подсвеченная.
local function key(r, label, selected)
  kit.fill(R(r.x, r.y + .003, r.w, r.h + .005), 0x050706, 3)
  kit.fill(r, selected and 0x56665a or 0x41443a, 3)
  kit.fill(R(r.x + .002, r.y + .004, r.w - .004, r.h - .009), selected and 0x303e32 or 0x242821, 2)
  kit.line(r.x + .004, r.y + .004, r.x + r.w - .004, r.y + .004, 0x686a57, 1)
  kit.text(R(r.x, r.y + .004, r.w, r.h), label, key_font_size, 0x0d100a, "centre", 2, face.engraved)
  kit.text(r, label, key_font_size, engraved_ink, "centre", 2, face.engraved)
end

-- Тумблер на два положения с лампами; right — правое положение.
local function switch(sw, left_label, right_label, right)
  local axis_x = sw.x + sw.w * .5
  local left_x, lamp_y = sw.x + .017, sw.y + .047
  local right_x = sw.x + sw.w - .017
  kit.fill(R(sw.x, sw.y + .025, sw.w, sw.h - .015), 0x070a08, 4)
  kit.text(R(sw.x - .004, sw.y, .047, .036), left_label, 5, engraved_ink, "centre", 1, face.engraved)
  kit.text(R(sw.x + sw.w - .043, sw.y, .047, .036), right_label, 5, engraved_ink, "centre", 1, face.engraved)
  kit.disc(left_x, lamp_y, 3.4, 0x3d4e3e)
  kit.disc(right_x, lamp_y, 3.4, 0x665642)
  kit.disc(left_x, lamp_y, 2.1, right and 0x132016 or 0x82e190)
  kit.disc(right_x, lamp_y, 2.1, right and 0xffa847 or 0x2b1c0f)
  local pivot_x, pivot_y = axis_x, lamp_y + .006
  local handle_x, handle_y = pivot_x + (right and .014 or -.014), pivot_y - .015
  kit.disc(pivot_x, pivot_y, 4.4, 0x424637)
  kit.disc(pivot_x, pivot_y, 3.1, 0x0e120c)
  kit.line(pivot_x, pivot_y, handle_x, handle_y, 0xa19d86, 3)
  kit.disc(handle_x, handle_y, 2.5, 0x6c6a57)
end

-- 14-сегментный индикатор с жёстким числом гнёзд, как у прибора: в каждом гнезде тускло горят все сегменты и точка
-- ('~' в DSEG14 зажигает все четырнадцать, '.' нулевой ширины ложится в точку предыдущего гнезда), значение прижато
-- вправо, пустое гнездо — '!' (шириной цифры). Кегль один на все индикаторы и не ужимается; ширину индикатора
-- подбирают под его гнёзда. Значение длиннее гнёзд — дефект вызова: надпись сокращают, число проходит через number.
local function positions(value) return #(value:gsub("%.", "")) end

local function lcd(screen, value, slots)
  local used = positions(value)
  if used > slots then error(string.format("captain console: '%s' takes %d slots of %d", value, used, slots), 2) end
  kit.fill(screen, 0x090c07, 2)
  kit.fill(R(screen.x + .003, screen.y + .005, screen.w - .006, screen.h - .010), 0x4a6140, 1)
  kit.line(screen.x + .006, screen.y + .010, screen.x + screen.w - .006, screen.y + .010, 0x637452, 1)
  local lit = string.rep("!", slots - used) .. (value:gsub(" ", "!"))
  kit.text(screen, string.rep("~.", slots), 6.5, 0x3d5035, "centre", 2, face.segments)
  kit.text(screen, lit, 6.5, 0x020602, "centre", 2, face.segments)
end

-- Число для индикатора: не помещается в гнёзда — прочерки во всех, как у прибора за пределом шкалы.
local function number(format, value, slots)
  local text = string.format(format, value)
  if positions(text) > slots then return string.rep("-", slots) end
  return text
end

-- Подпись на стекле сонара: тёмная плашка шириной в строку, чтобы картинка оставалась видна вокруг.
local function readout(area, value, paint, align)
  local size, padding = 7, 3
  local w = kit.size()
  local width = (kit.text_width(value, size, face.readout) + 2 * padding) * kit.scale() / w
  local plate = R(area.x, area.y, math.min(area.w, width), area.h)
  if align == "right" then plate.x = area.x + area.w - plate.w end
  nk.canvas.fill_rect(kit.pixels(plate), kit.scale(), { 0x06 / 255, 0x18 / 255, 0x12 / 255, 224 / 255 })
  kit.text(plate, value, size, paint, "centre", padding, face.readout)
end

local function thrust_lever(value, engaged)
  local track = L.thrust
  kit.fill(track, 0x242820, 3)
  local y = track.y + track.h * .5
  local start_x, end_x = track.x, track.x + track.w
  kit.line(start_x, y, end_x, y, 0x090c07, 5)
  for _, fraction in ipairs({ 0, .25, .5, .75, 1 }) do
    local x = start_x + (end_x - start_x) * fraction
    kit.line(x, y - .018, x, y + .018, fraction == .5 and 0xb5ab79 or 0x666954, 1)
  end
  local x = start_x + (end_x - start_x) * (.5 + value * .5)
  local half_x, half_y = .007, .023
  kit.fill(R(x - half_x, y - half_y, 2 * half_x, 2 * half_y), 0x0a100c, 2)
  kit.fill(R(x - half_x + .0015, y - half_y, 2 * half_x - .003, 2 * half_y - .003), engaged and 0x9c926a or 0x5c6d62, 2)
end

local function depth_control(view)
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
  local colour = not view.power.engines and 0x64736b or helm.automatic and autopilot_ink or engraved_ink
  local opening = profile_opening
  if y >= opening.y and y <= opening.y + opening.h then
    local dashes = 30
    local pitch = opening.w / dashes
    for i = 0, dashes - 1 do
      local x = opening.x + i * pitch
      kit.line(x, y, x + pitch * .62, y, colour, 1)
    end
  end
  kit.fill(L.depth_control, 0x2a2e24, 3)
  local x = track.x + track.w * .5
  local bottom = track.y + track.h
  kit.line(x, track.y, x, bottom, 0x090c07, 4)
  for _, tick in ipairs({ track.y, lerp(track.y, neutral, .5), neutral, lerp(neutral, bottom, .5), bottom }) do
    local length = tick == neutral and .007 or .004
    kit.line(track.x + .003, tick, track.x + .003 + length, tick, 0x788671, 1)
  end
  local grip = clamp(y, track.y, bottom)
  kit.fill(R(track.x + .005, grip - .009, track.w - .010, .021), 0x101611, 2)
  kit.fill(R(track.x + .007, grip - .008, track.w - .014, .015), colour, 1)
  kit.line(track.x + .010, grip, track.x + track.w - .010, grip, 0x334137, 1)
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

-- Превью курса поверх картинки сонара в каждом кадре: пунктир пеленга от корпуса и дуга от носа до него, янтарная,
-- когда отпускание задаст курс. Длины — в долях плана, толщина как у картинки сонара в 512 текселей.
local function course_preview(view, operator, x, y)
  local course = preview(view, operator, x, y)
  if not course then return end
  local motion = view.motion
  local angle = remainder(course - motion.heading, turn)
  local area = plan_area
  local ox, oy = cabin.sonar_point("plan", motion.position.x, motion.position.y, motion.position.z)
  ox, oy = (ox - area.x) / area.w, (oy - area.y) / area.h
  local function at(bearing, distance)
    return area.x + area.w * (ox + distance * math.sin(bearing)), area.y + area.h * (oy - distance * math.cos(bearing))
  end
  local paint = course_ready(view, operator) and sonar_amber or sonar_phosphor
  local _, h = kit.size()
  local weight = 2.1 * area.h * h / 512 / kit.scale()
  local bearing_length, bearing_dash = .23, .034
  local start = 0
  while start < bearing_length do
    local x1, y1 = at(angle, start)
    local x2, y2 = at(angle, math.min(start + .57 * bearing_dash, bearing_length))
    kit.line(x1, y1, x2, y2, paint, weight)
    start = start + bearing_dash
  end
  local arc_radius, arc_dash, arc_step = .145, .21, .035
  local span = math.abs(angle)
  local side = angle < 0 and -1 or 1
  start = 0
  while start < span do
    local finish = math.min(start + .60 * arc_dash, span)
    local pieces = math.max(1, math.ceil((finish - start) / arc_step))
    for i = 0, pieces - 1 do
      local x1, y1 = at(side * lerp(start, finish, i / pieces), arc_radius)
      local x2, y2 = at(side * lerp(start, finish, (i + 1) / pieces), arc_radius)
      kit.line(x1, y1, x2, y2, paint, weight)
    end
    start = start + arc_dash
  end
end

local function offsets(label, position, motion)
  local dx, dz = cabin.plan_offset(position.x, position.y, position.z)
  return string.format("%s  X %+.1f  Z %+.1f m", label, dx, dz)
end

-- operator == nil — прохожий: без превью курса, которое принадлежит жесту оператора.
local function sonar_plot(view, operator, which, x, y)
  local plan = which == "plan"
  local area = plan and plan_area or profile_area
  local opening = plan and plan_opening or profile_opening
  local helm = view.helm
  local frame = L.sonar_frame_overhang
  kit.fill(R(area.x - frame, area.y - .022, area.w + 2 * frame, area.h + .044), 0x2b2e25, 8)
  kit.fill(R(area.x - .014, area.y - .017, area.w + .028, area.h + .034), 0x10140e, 6)
  kit.fill(R(area.x - .007, area.y - .009, area.w + .014, area.h + .018), 0x040a07, 4)
  for _, sx in ipairs({ area.x - .010, area.x + area.w + .010 }) do
    for _, sy in ipairs({ area.y - .012, area.y + area.h + .012 }) do
      kit.disc(sx, sy, 1.9, 0x545647)
      kit.line(sx - .003, sy + .003, sx + .003, sy - .003, 0x121510, 1)
    end
  end
  local image = cabin.sonar_image(which)
  if image then kit.image(area, image) else kit.fill(area, 0x03100a) end
  if plan and operator then course_preview(view, operator, x, y) end
  -- Внутренняя рамка лежит перед картинкой и срезает крайние тексели.
  local lip = L.sonar_rim
  local face_h = lip * L.aspect
  kit.fill(R(area.x - lip, area.y - face_h, area.w + 2 * lip, 2 * face_h), 0x1e231a)
  kit.fill(R(area.x - lip, area.y + area.h - face_h, area.w + 2 * lip, 2 * face_h), 0x292c22)
  kit.fill(R(area.x - lip, opening.y, 2 * lip, opening.h), 0x101810)
  kit.fill(R(opening.x + opening.w, opening.y, 2 * lip, opening.h), 0x181f16)
  local top = opening.y + .014
  local bottom = opening.y + opening.h - .014
  local left = opening.x + .011
  local right = opening.x + opening.w - .011
  local row = .035
  local sonar = view.sonar
  if plan then
    if sonar.mark then
      local label = sonar.mark.name == "PORT" and "PORT" or "MARK"
      readout(R(left, bottom - 2 * row, right - left, row), offsets(label, sonar.mark.position, view.motion), kit.amber, "left")
    end
    if helm.automatic then
      readout(R(left, bottom - row, right - left, row), offsets("SET", helm.target, view.motion), autopilot_ink, "left")
    end
    local course = operator and preview(view, operator, x, y)
    if course then
      local ready = course_ready(view, operator)
      local message = ready and "RELEASE TO SET" or operator.press and "HOLD TO SET" or "PREVIEW"
      readout(R(left, top, right - left, row), string.format("%s  %03d", message, cabin.degrees(course)),
              ready and kit.amber or phosphor, "right")
    end
  else
    depth_control(view)
    if sonar.target_y then
      readout(R(left, top, right - left, row), string.format("MARK %.1f m", -sonar.target_y), kit.amber, "right")
    end
    local lift = helm.vertical
    local depth_label
    if helm.automatic then
      depth_label = string.format("DEPTH SET %.1f m", -helm.target.y)
    else
      depth_label = string.format("%s %.0f%%", lift > 0 and "RISE" or lift < 0 and "DIVE" or "LIFT", math.abs(lift) * 100)
    end
    readout(R(left, top + row, right - left, row), depth_label, helm.automatic and autopilot_ink or engraved_ink, "right")
  end
end

local function lever(value)
  if math.abs(value) < .025 then return 0 end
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
  local powered = view.power.engines
  if kit.press() then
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
    elseif not kit.down() then
      if view.tick - press.tick < L.course_hold_ticks then
        cmd:send("mark_plan", press.target[1], press.target[2], press.target[3])
      else
        cmd:send("set_course", press.course)
      end
      operator.press = nil
    end
  end
  if not kit.down() then operator.dragging = nil end
end

local function draw(view, operator, cmd)
  kit.begin(operator, false)
  local x, y = kit.cursor()
  if operator then operate(view, operator, cmd, x, y) end
  local helm = view.helm
  local powered = view.power.engines
  local motion = view.motion
  local sonar = view.sonar
  kit.fill(R(0, 0, 1, 1), 0x10110c)

  switch(L.sonar_switch, "PASS", "ACT", sonar.active)
  -- Ширина индикатора — под его гнёзда: гнездо DSEG14 при кегле 6,5 занимает ~0,0137 ширины пульта, точка места не
  -- занимает. Курс — 7 гнёзд, скорость — 4 (+12.3), координата — 5 (-1234.5), глубина — 4, режим и стыковка — 6.
  local course = R(.141, .013, .110, .051)
  lcd(course, string.format("%03d/%03d", cabin.degrees(motion.heading), cabin.degrees(helm.ordered_course)), 7)
  kit.text(R(course.x - .002, .065, .060, .036), "ACTUAL", 6, engraved_ink, "centre", 1, face.engraved)
  kit.text(R(course.x + course.w - .058, .065, .060, .036), "SET", 6, engraved_ink, "centre", 1, face.engraved)
  local function metric(mx, width, label, value, slots)
    lcd(R(mx, .013, width, .051), value, slots)
    kit.text(R(mx, .065, width, .036), label, 6, engraved_ink, "centre", 1, face.engraved)
  end
  metric(.258, .069, "FWD", number("%+.1f", motion.forward_speed, 4), 4)
  metric(.334, .069, "VTL", number("%+.1f", motion.vertical_speed, 4), 4)
  metric(.410, .083, "X", number("%.1f", motion.position.x, 5), 5)
  metric(.500, .083, "Z", number("%.1f", motion.position.z, 5), 5)
  metric(.590, .069, "DEPTH", number("%.1f", -motion.position.y, 4), 4)
  kit.text(R(.670, .009, .309, .031), "SONAR SCALE", 7, engraved_ink, "centre", 4, face.engraved)
  for i, range in ipairs(sonar.ranges) do
    key(L.range_buttons[i], string.format("%.0f m", range), sonar.scale == i)
  end

  sonar_plot(view, operator, "plan", x, y)
  sonar_plot(view, operator, "profile", x, y)
  local function caption(r, label)
    kit.text(R(r.x, .836, r.w, .036), label, 6, engraved_ink, "centre", 1, face.engraved)
  end
  caption(L.sonar_plan, "PLAN VIEW")
  caption(L.sonar_profile, "PROFILE VIEW")
  kit.text(R(.935, .836, .065, .036), helm.automatic and "DEPTH" or "LIFT", 6, engraved_ink, "centre", 1, face.engraved)

  switch(L.auto_switch, "MAN", "AUTO", helm.automatic)
  key(L.reset_thrust, "HEAVETO")
  local mode = not powered and "ERROR" or helm.mode == "holding" and "STILL" or helm.mode == "cruising" and "CRUISE"
               or helm.coast and "DRIFT" or "MANUAL"
  -- Индикаторы над клавишами — той же высоты, что верхние.
  lcd(R(L.cruise.x, .875, L.cruise.w, .051), mode, 6)
  key(L.cruise, "CRUISE", sonar.destination and helm.automatic and powered)
  local hint = R(.358, .889, .097, .040)
  if operator then
    kit.text(hint, "EXIT  ESC / S", key_font_size, engraved_ink, "centre", 1, face.engraved)
  elseif view.crew.aimed_at == "captain" then
    kit.text(hint, "OPEN  E", key_font_size, phosphor, "centre", 1, face.engraved)
  end
  key(L.forward_scope, "PERISCOPE")
  if view.radio.mark then key(L.radio_target, "RADIO") end

  local docking = view.airlock.docking
  if docking then
    local latched = docking.status == "berthed"
    local ready = docking.status == "ready"
    key(L.port_mark, "PORT")
    key(L.dock, latched and "UNDOCK" or "DOCK", latched or ready)
    local label = latched and "LATCH" or ready and "READY" or docking.status == "capturing" and "CPTR"
                  or docking.status == "align" and "ALIGN" or docking.status == "slow_down" and "SLOW"
                  or number("%.1f", docking.distance, 6)
    lcd(R(L.dock.x, .875, L.dock.w, .051), label, 6)
  end

  thrust_lever(helm.command_thrust, not helm.automatic and powered)
  kit.text(R(.477, .889, .072, .037), "ASTERN", 6, engraved_ink, "left", 1, face.engraved)
  kit.text(R(L.thrust.x + L.thrust.w * .5 - .045, .889, .090, .037), string.format("%+.0f%%", helm.command_thrust * 100),
           6, engraved_ink, "centre", 1, face.engraved)
  kit.text(R(L.thrust.x + L.thrust.w - .072, .889, .072, .037), "AHEAD", 6, engraved_ink, "right", 1, face.engraved)
  kit.finish()
end

return draw
