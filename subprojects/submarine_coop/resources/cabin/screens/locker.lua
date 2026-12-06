-- Шкаф: запас на полке и в карманах того, кто смотрит, перенос по одной штуке.
local kit = require("screens/kit")
local names = { "TOOLS", "PARTS" }
local put = kit.rect(0.11, 0.74, 0.31, 0.17)
local take = kit.rect(0.58, 0.74, 0.31, 0.17)

local function draw(view, operator, cmd)
  kit.begin(operator)
  local locker = view.locker
  kit.title("LOCKER")
  kit.text(kit.rect(0.51, 0.098, 0.416, 0.108), "STORE / POCKET", 20, kit.dim, "right")
  for i, name in ipairs(names) do
    local row = kit.rows[i]
    kit.fill(row, locker.selected == i and kit.selected or kit.tile, 4)
    kit.text(kit.rect(0.105, row.y, 0.40, row.h), name, 33)
    kit.text(kit.rect(0.53, row.y, 0.35, row.h), string.format("%d / %d", locker.stock[i], view.crew.pockets[i]),
             32, kit.mint, "right")
  end
  local row = kit.row_pressed(#names)
  if row then cmd:send("locker_select", row) end
  if kit.button(put, "PUT") then cmd:send("locker_put") end
  if kit.button(take, "TAKE") then cmd:send("locker_take") end
  kit.finish()
end

return draw
