-- Модуль для проверки хоста панелей (submarine_coop_screens_verify): вложенная таблица и вызываемая таблица.
return {rows = {{h = 1}, {h = 2}}, call = setmetatable({}, {__call = function(_, x) return x + 1 end})}
