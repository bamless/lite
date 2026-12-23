local core = require "core"
local common = require "core.common"
local style = require "core.style"
local Doc = require "core.doc"
local DocView = require "core.docview"
local View = require "core.view"
local Object = require "core.object"


local SingleLineDoc = Doc:extend()

function SingleLineDoc:insert(line, col, text)
  SingleLineDoc.super.insert(self, line, col, text:gsub("\n", ""))
end


local CommandView = DocView:extend()
local SuggestionsOverlay = Object:extend()

CommandView.max_suggestions = 10

local noop = function() end

local default_state = {
  submit = noop,
  suggest = noop,
  cancel = noop,
  should_refresh = noop,
}


function CommandView:new()
  CommandView.super.new(self, SingleLineDoc())
  self.suggestion_idx = 1
  self.suggestions = {}
  self.suggestions_height = 0
  self.last_change_id = 0
  self.gutter_width = 0
  self.gutter_text_brightness = 0
  self.selection_offset = 0
  self.state = default_state
  self.font = "font"
  self.size.y = 0
  self.label = ""
  local rv = core.root_view
  rv:add_overlay(SuggestionsOverlay(self), core.root_view.OVERLAY_POPUP)
end


function CommandView:get_name()
  return View.get_name(self)
end


function CommandView:get_line_screen_position()
  local x = CommandView.super.get_line_screen_position(self, 1)
  local _, y = self:get_content_offset()
  local lh = self:get_line_height()
  return x, y + (self.size.y - lh) / 2
end


function CommandView:get_scrollable_size()
  return 0
end


function CommandView:scroll_to_make_visible()
  -- no-op function to disable this functionality
end


function CommandView:get_text()
  return self.doc:get_text(1, 1, 1, math.huge)
end


function CommandView:set_text(text, select)
  self.doc:remove(1, 1, math.huge, math.huge)
  self.doc:text_input(text)
  if select then
    self.doc:set_selection(math.huge, math.huge, 1, 1)
  end
end


function CommandView:move_suggestion_idx(dir)
  local n = self.suggestion_idx + dir
  self.suggestion_idx = common.clamp(n, 1, #self.suggestions)
  self:complete()
  self.last_change_id = self.doc:get_change_id()
end


function CommandView:complete()
  if #self.suggestions > 0 then
    self:set_text(self.suggestions[self.suggestion_idx].text)
  end
end


function CommandView:submit()
  local suggestion = self.suggestions[self.suggestion_idx]
  local text = self:get_text()
  local submit = self.state.submit
  self:exit(true)
  submit(text, suggestion)
end


function CommandView:enter(text, submit, suggest, cancel, should_refresh)
  if self.state ~= default_state then
    return
  end
  self.state = {
    submit = submit or noop,
    suggest = suggest or noop,
    cancel = cancel or noop,
    should_refresh = should_refresh or noop,
  }
  core.set_active_view(self)
  self:update_suggestions()
  self.gutter_text_brightness = 100
  self.label = text .. ": "
end


function CommandView:exit(submitted, inexplicit)
  if core.active_view == self then
    core.set_active_view(core.last_active_view)
  end
  local cancel = self.state.cancel
  self.state = default_state
  self.doc:reset()
  self.suggestions = {}
  if not submitted then cancel(not inexplicit) end
end


function CommandView:get_gutter_width()
  return self.gutter_width
end


function CommandView:get_suggestion_line_height()
  return self:get_font():get_height() + style.padding.y
end


local function get_suggestions(self, text)
  local t = self.state.suggest(text) or {}
  local res = {}
  for i, item in ipairs(t) do
    if i == self.max_suggestions then
      break
    end
    if type(item) == "string" then
      item = { text = item }
    end
    res[i] = item
  end
  return res
end


function CommandView:update_suggestions()
  self.typed_text = self:get_text()
  self.suggestions = get_suggestions(self, self.typed_text)
  self.suggestion_idx = 1
end


function CommandView:refresh_suggestions()
  local selected = self.suggestions[self.suggestion_idx]
  local was_picked = selected
    and (self.suggestion_idx > 1 or self:get_text() ~= self.typed_text)

  -- picking a suggestion replaces the text, so match what was typed
  self.suggestions = get_suggestions(self, self.typed_text)
  self.suggestion_idx = 1
  if not was_picked then return end

  for i, item in ipairs(self.suggestions) do
    if item.text == selected.text then
      self.suggestion_idx = i
      return
    end
  end
  -- better matches pushed it out, but it's still what gets submitted
  self.suggestion_idx = math.max(#self.suggestions, 1)
  self.suggestions[self.suggestion_idx] = selected
end


function CommandView:update()
  CommandView.super.update(self)

  if core.active_view ~= self and self.state ~= default_state then
    self:exit(false, true)
  end

  -- update suggestions if text has changed
  if self.last_change_id ~= self.doc:get_change_id() then
    self:update_suggestions()
    self.last_change_id = self.doc:get_change_id()
  elseif self.state.should_refresh() then
    self:refresh_suggestions()
    core.request_redraw()
  end

  -- update gutter width.
  local dest = self:get_font():get_width(self.label) + style.padding.x
  if self.size.y <= 0 then
    self.gutter_width = dest
  else
    self:move_towards("gutter_width", dest)
  end

  -- update suggestions box height
  local lh = self:get_suggestion_line_height()
  if self.state == default_state and self.size.y <= 0 then
    self.gutter_text_brightness = 0
    self.suggestions_height = #self.suggestions * lh
    self.selection_offset = self.suggestion_idx * lh
  else
    -- gutter text colour brightness, suggestions box height, and the offset
    -- of the highlight under the selected suggestion
    self:move_towards("gutter_text_brightness", 0, 0.1)
    self:move_towards("suggestions_height", #self.suggestions * lh)
    self:move_towards("selection_offset", self.suggestion_idx * lh)
  end

  -- update size based on whether this is the active_view
  dest = 0
  if self == core.active_view then
    dest = style.font:get_height() + style.padding.y * 2
  end
  self:move_towards(self.size, "y", dest)
end


function CommandView:draw_line_highlight()
  -- no-op function to disable this functionality
end


function CommandView:draw_line_gutter(idx, x, y)
  local yoffset = self:get_line_text_y_offset()
  local pos = self.position
  local color = common.lerp(style.text, style.accent, self.gutter_text_brightness / 100)
  core.push_clip_rect(pos.x, pos.y, self:get_gutter_width(), self.size.y)
  x = x + style.padding.x
  renderer.draw_text(self:get_font(), self.label, x, y + yoffset, color)
  core.pop_clip_rect()
end


local function get_suggestions_rect(self)
  local h = math.ceil(self.suggestions_height)
  return self.position.x, self.position.y - h - style.divider_size, self.size.x, h
end


local function get_suggestion_at(self, px, py)
  local rx, ry, rw, rh = get_suggestions_rect(self)
  if px < rx or px >= rx + rw or py < ry or py >= ry + rh then
    return nil
  end
  local lh = self:get_suggestion_line_height()
  local idx = math.floor((self.position.y - style.divider_size - py) / lh) + 1
  if idx >= 1 and idx <= #self.suggestions then
    return idx
  end
end


local function draw_suggestions_box(self)
  local lh = self:get_suggestion_line_height()
  local dh = style.divider_size
  local x, _ = self:get_line_screen_position()
  local rx, ry, rw, rh = get_suggestions_rect(self)

  -- draw suggestions background
  if #self.suggestions > 0 then
    renderer.draw_rect(rx, ry, rw, rh, style.background3)
    renderer.draw_rect(rx, ry - dh, rw, dh, style.divider)
    local y = self.position.y - self.selection_offset - dh
    renderer.draw_rect(rx, y, rw, lh, style.line_highlight)
  end

  -- draw suggestion text
  core.push_clip_rect(rx, ry, rw, rh)
  for i, item in ipairs(self.suggestions) do
    local color = (i == self.suggestion_idx) and style.accent or style.text
    local y = self.position.y - i * lh - dh
    common.draw_text(self:get_font(), color, item.text, nil, x, y, 0, lh)

    if item.info then
      local w = self.size.x - x - style.padding.x
      common.draw_text(self:get_font(), style.dim, item.info, "right", x, y, w, lh)
    end
  end
  core.pop_clip_rect()
end


function SuggestionsOverlay:new(view)
  self.view = view
end


function SuggestionsOverlay:is_active()
  return #self.view.suggestions > 0
end


function SuggestionsOverlay:get_suggestion_at(x, y)
  if core.active_view ~= self.view then return nil end
  return get_suggestion_at(self.view, x, y)
end


function SuggestionsOverlay:captures_point(x, y)
  return self:get_suggestion_at(x, y) ~= nil
end


function SuggestionsOverlay:on_mouse_moved(x, y)
  self.view.suggestion_idx = self:get_suggestion_at(x, y) or self.view.suggestion_idx
end


function SuggestionsOverlay:on_mouse_pressed(button, x, y)
  local idx = self:get_suggestion_at(x, y)
  if not idx then return false end
  if button == "left" then
    self.view.suggestion_idx = idx
    self.view:complete()
    self.view:submit()
  end
  return true
end


function SuggestionsOverlay:on_mouse_wheel()
  local mouse = core.root_view.mouse
  return self:get_suggestion_at(mouse.x, mouse.y) ~= nil
end


function SuggestionsOverlay:draw()
  draw_suggestions_box(self.view)
end


return CommandView
