-- Шкаф: запас на полке и в карманах того, кто смотрит, перенос по одной штуке.
local names = { "TOOLS", "PARTS" }
local put = kit.rect(0.11, 0.74, 0.31, 0.17)
local take = kit.rect(0.58, 0.74, 0.31, 0.17)

function draw(ui, view)
  local locker = view.locker
  kit.title(ui, "LOCKER")
  kit.text(ui, kit.rect(0.51, 0.098, 0.416, 0.108), "STORE / POCKET", 20, kit.dim, "right")
  for i, name in ipairs(names) do
    local row = kit.rows[i]
    kit.fill(ui, row, locker.selected == i and kit.selected or kit.tile, 4)
    kit.text(ui, kit.rect(0.105, row.y, 0.40, row.h), name, 33)
    kit.text(ui, kit.rect(0.53, row.y, 0.35, row.h), string.format("%d / %d", locker.stock[i], view.crew.pockets[i]),
             32, kit.mint, "right")
  end
  kit.button(ui, put, "PUT")
  kit.button(ui, take, "TAKE")
end

function input(event, view, operator, cmd)
  if not event.primary then return end
  local row = kit.row_at(event.x, event.y)
  if row and row <= #names then cmd:send("locker_select", row) end
  if kit.inside(take, event.x, event.y) then cmd:send("locker_take") end
  if kit.inside(put, event.x, event.y) then cmd:send("locker_put") end
end
