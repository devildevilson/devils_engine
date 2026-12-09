-- Шкаф: запас на полке и в карманах того, кто смотрит, перенос по одной штуке.
local style = require("screens/style")

-- Строки экрана (позже — ключи локализации).
local text = { title = "LOCKER", columns = "STORE / POCKET", put = "PUT", take = "TAKE", suit = "SUIT: %s", no_suit = "NONE" }
local names = { "TOOLS", "PARTS" } -- строки списка по номеру ячейки

-- Подпись столбцов справа от заголовка.
local columns_place = style.rect(0.51, 0.098, 0.416, 0.108)
local columns_size = 20 -- кегль, px
-- В строке списка: название слева, «полка / карманы» справа (x и ширина; y и высота — у строки).
local name_x, name_w, name_size = 0.105, 0.40, 33
local count_x, count_w, count_size = 0.53, 0.35, 32
local row_radius = 4 -- скругление строки, px
local put = style.rect(0.11, 0.81, 0.31, 0.14)
local take = style.rect(0.58, 0.81, 0.31, 0.14)
-- Костюм: кнопка под списком; нажатие надевает следующий костюм из шкафа, после последнего — снимает.
local suit = style.rect(0.07, 0.655, 0.86, 0.13)
local suit_size = 26 -- кегль, px

local function draw(view, operator, cmd)
  style.begin(operator)
  local locker = view.locker
  style.title(text.title)
  style.text(columns_place, text.columns, columns_size, style.dim, "right")
  for i, name in ipairs(names) do
    local row = style.rows[i]
    style.fill(row, locker.selected == i and style.selected or style.tile, row_radius)
    style.text(style.rect(name_x, row.y, name_w, row.h), name, name_size)
    style.text(style.rect(count_x, row.y, count_w, row.h), string.format("%d / %d", locker.stock[i], view.crew.pockets[i]),
             count_size, style.mint, "right")
  end
  local row = style.row_pressed(#names)
  if row then cmd:send("locker_select", row) end
  if style.button(put, text.put) then cmd:send("locker_put") end
  if style.button(take, text.take) then cmd:send("locker_take") end
  local worn = view.crew.suit -- 0: без костюма
  local suit_name = worn == 0 and text.no_suit or string.upper(view.suits[worn])
  if style.button(suit, string.format(text.suit, suit_name), style.tile, suit_size) then
    if worn < #view.suits then cmd:send("wear_suit", worn + 1) else cmd:send("take_off_suit") end
  end
  style.finish()
end

return draw
