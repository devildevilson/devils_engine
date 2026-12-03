nk.style_from_table({
  window = {0.017, 0.021, 0.031, 1.0},
  text = {0.78, 0.82, 0.89, 1.0},
  button = {0.031, 0.043, 0.063, 1.0},
  button_hover = {0.055, 0.077, 0.11, 1.0},
  button_active = {0.07, 0.11, 0.16, 1.0},
  border = {0.07, 0.09, 0.12, 1.0},
})

local language = initial_language
local show_wrapping = true
local narrow = false
local show_faction = true
local cost = -4.25
local maintenance_key = l.key("journal.maintenance")
local relics_report_key = l.key("journal.relics_report")
local audience_key = l.key("journal.audience")
local counts = {1, 2, 5, 11, 21}
local count_index = 1
local formal = true
local selected

local function button_row(height, labels)
  nk.layout.row_template_begin(height)
  nk.layout.row_template_push_static(outline_gutter)
  for _ = 1, #labels do
    nk.layout.row_template_push_dynamic()
  end
  nk.layout.row_template_push_static(outline_gutter)
  nk.layout.row_template_end()
  nk.spacing(1)

  local pressed
  for index, label in ipairs(labels) do
    if nk.button(label) then
      pressed = index
    end
  end
  return pressed
end

local function draw_basic_messages(terms)
  local pressed = button_row(32, {
    l(show_faction and "ui.hide_faction" or "ui.reveal_faction").text,
    l("ui.flip_sign").text,
  })
  if pressed == 1 then
    show_faction = not show_faction
    selected = nil
  elseif pressed == 2 then
    cost = -cost
  end
  local grammar = button_row(32, {
    l("ui.next_count").text,
    l("ui.change_register").text,
  })
  if grammar == 1 then
    count_index = count_index % #counts + 1
  elseif grammar == 2 then
    formal = not formal
    selected = nil
  end

  draw_message(l("address_form.character.king").fragments, terms)
  draw_message(l("help.resolve").fragments, terms)
  local clicked = draw_message(l("journal.relic_transfer", {
    actor = actor, count = 3, recipient = show_faction and faction or hidden_faction,
  }).fragments, terms)
  clicked = draw_message(l("journal.introduced", {actor = actor}).fragments, terms) or clicked
  draw_message(l(maintenance_key, {amount = cost, chance = 0.125}).fragments, terms)
  draw_message(l(relics_report_key, {count = counts[count_index]}).fragments, terms)
  clicked = draw_message(l(audience_key, {actor = actor, register = formal and "formal" or "familiar"}).fragments, terms) or clicked
  draw_message(l("help.fallback").fragments, terms)
  return clicked
end

local function draw_wrapping_examples(terms)
  local width = math.floor(math.max(1, math.min(narrow and 360 or 680, viewport_width - 36)))
  nk.layout.row_static(math.max(80, viewport_height - 108), width, 1)
  if not nk.group.begin("wrap_samples", nk.panel_flags.border) then
    return
  end

  if draw_message_button(l(narrow and "ui.wide" or "ui.narrow").fragments) then
    narrow = not narrow
  end
  draw_message(l("wrap.plain").fragments, terms)
  draw_message(l("wrap.styled").fragments, terms)
  local clicked = draw_message(l("wrap.portraits", {
    scout = actor, envoy = envoy, marshal = marshal,
  }).fragments, terms)
  clicked = draw_message(l("wrap.chronicle", {
    scout = actor, envoy = envoy, marshal = marshal, faction = faction,
  }).fragments, terms) or clicked
  draw_message(l("wrap.long_word").fragments, terms)
  nk.group.fin()
  return clicked
end

return function()
  if nk.begin("localization", {0, 0, viewport_width, viewport_height}, nk.panel_flags.no_scrollbar) then
    nk.push_font(21)
    local pressed = button_row(34, {
      language == "ru" and "English" or "Русский",
      l("ui.basics").text,
      l("ui.wrapping").text,
    })
    if pressed == 1 then
      language = language == "ru" and "en" or "ru"
      select_language(language)
      selected = nil
    elseif pressed == 2 then
      show_wrapping = false
      selected = nil
    elseif pressed == 3 then
      show_wrapping = true
      selected = nil
    end

    nk.pop_font()
    nk.push_font(22)
    local terms = {resolve = l("ui.resolve_tip").text}
    local clicked
    if show_wrapping then
      clicked = draw_wrapping_examples(terms)
    else
      clicked = draw_basic_messages(terms)
    end
    if clicked then
      selected = clicked
    end
    if selected then
      nk.layout.row_dynamic(28, 1)
      nk.label(selected.text .. "  #" .. selected.link.id, nil, nk.text_align.left)
    end
    show_message_tooltip()
    nk.pop_font()
  end
  nk.fin()
end
