-- Общее для экранов постов: цвета 0xRRGGBB, прямоугольники в долях окна {x, y, w, h} и
-- простые элементы. Исполняется в окружении каждого экрана перед его собственным скриптом.
kit = {
  ink = 0xdceee6, dim = 0x93acae, mint = 0x9de6c7, amber = 0xf4c171,
  panel = 0x101d24, tile = 0x1f353e, selected = 0x355760,
}

function kit.rect(x, y, w, h) return { x = x, y = y, w = w, h = h } end

function kit.inside(r, x, y)
  return x >= r.x and x <= r.x + r.w and y >= r.y and y <= r.y + r.h
end

function kit.fill(ui, r, colour, radius) ui:fill(r.x, r.y, r.w, r.h, colour, radius) end

-- Текст вписывается в прямоугольник: size — желаемый размер шрифта в пикселях холста.
function kit.text(ui, r, value, size, colour, align, padding)
  ui:text(r.x, r.y, r.w, r.h, value, size, colour or kit.ink, align, padding)
end

function kit.button(ui, r, label, colour, size)
  kit.fill(ui, r, colour or kit.selected, 4)
  kit.text(ui, r, label, size or 27, kit.ink, "centre")
end

function kit.title(ui, name)
  kit.text(ui, kit.rect(0.065, 0.038, 0.87, 0.18), name, 48)
  ui:fill(0.075, 0.222, 0.85, 0.006, kit.selected)
end

-- Три строки списка, общие для статуса, радио и шкафа.
kit.rows = { kit.rect(0.07, 0.27, 0.86, 0.17), kit.rect(0.07, 0.47, 0.86, 0.17), kit.rect(0.07, 0.67, 0.86, 0.17) }

function kit.row_at(x, y)
  for i, r in ipairs(kit.rows) do
    if kit.inside(r, x, y) then return i end
  end
  return nil
end
