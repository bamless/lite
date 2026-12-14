local core = require "core"
local common = require "core.common"
local style = require "core.style"
local keymap = require "core.keymap"
local Object = require "core.object"
local View = require "core.view"
local DocView = require "core.docview"
local TabBar = require "core.tabbar"
local ContextMenu = require "core.contextmenu"


local EmptyView = View:extend()

local function draw_text(x, y, color)
  local th = style.big_font:get_height()
  local dh = th + style.padding.y * 2
  x = renderer.draw_text(style.big_font, "lite", x, y + (dh - th) / 2, color)
  x = x + style.padding.x
  renderer.draw_rect(x, y, math.ceil(1 * style.scale), dh, color)
  local lines = {
    { fmt = "%s to run a command", cmd = "core:find-command" },
    { fmt = "%s to open a file from the project", cmd = "core:find-file" },
  }
  th = style.font:get_height()
  y = y + (dh - th * 2 - style.padding.y) / 2
  local w = 0
  for _, line in ipairs(lines) do
    local text = string.format(line.fmt, keymap.get_binding(line.cmd))
    w = math.max(w, renderer.draw_text(style.font, text, x + style.padding.x, y, color))
    y = y + th + style.padding.y
  end
  return w, dh
end

function EmptyView:draw()
  self:draw_background(style.background)
  local w, h = draw_text(0, 0, { 0, 0, 0, 0 })
  local x = self.position.x + math.max(style.padding.x, (self.size.x - w) / 2)
  local y = self.position.y + (self.size.y - h) / 2
  draw_text(x, y, style.dim)
end


local Node = Object:extend()

function Node:new(type)
  self.type = type or "leaf"
  self.position = { x = 0, y = 0 }
  self.size = { x = 0, y = 0 }
  self.views = {}
  self.views_history = {}
  self.divider = 0.5
  if self.type == "leaf" then
    self.tab_bar = TabBar(self)
    self.always_draw_tabs = true
    self:add_view(EmptyView())
  end
end


function Node:should_show_tabs()
  if self.type ~= "leaf" or self.locked then
    return false
  end
  if #self.views > 1 then
    return true
  end
  return self.always_draw_tabs and not self.active_view:is(EmptyView)
end


function Node:propagate(fn, ...)
  self.a[fn](self.a, ...)
  self.b[fn](self.b, ...)
end


function Node:on_mouse_moved(x, y, ...)
  if self.type == "leaf" then
    if self:should_show_tabs() then
      self.tab_bar:on_mouse_moved(x, y, ...)
    end
    self.active_view:on_mouse_moved(x, y, ...)
  else
    self:propagate("on_mouse_moved", x, y, ...)
  end
end


function Node:on_mouse_released(...)
  if self.type == "leaf" then
    if self:should_show_tabs() then
      self.tab_bar:on_mouse_released(...)
    end
    self.active_view:on_mouse_released(...)
  else
    self:propagate("on_mouse_released", ...)
  end
end


function Node:consume(node)
  for k, _ in pairs(self) do self[k] = nil end
  for k, v in pairs(node) do self[k] = v   end
  if self.tab_bar then
    self.tab_bar.node = self
  end
end


local type_map = { up="vsplit", down="vsplit", left="hsplit", right="hsplit" }

function Node:split(dir, view, locked)
  assert(self.type == "leaf", "Tried to split non-leaf node")
  local type = assert(type_map[dir], "Invalid direction")
  local last_active = core.active_view
  local child = Node()
  child:consume(self)
  self:consume(Node(type))
  self.a = child
  self.b = Node()
  if view then self.b:add_view(view) end
  if locked then
    self.b.locked = locked
    core.set_active_view(last_active)
  end
  if dir == "up" or dir == "left" then
    self.a, self.b = self.b, self.a
  end
  return child
end


function Node:remove_from_history(view)
  for i = #self.views_history, 1, -1 do
    if self.views_history[i] == view then
      table.remove(self.views_history, i)
    end
  end
end


-- Closing a view only moves focus when it was the active one. Closing a
-- background tab leaves both the node's active view and the focus alone.
function Node:close_view(root, view)
  local do_close = function()
    -- `try_close` may ask first (unsaved changes), and in the meantime the
    -- view can already have been closed some other way
    local idx = self:get_view_idx(view)
    if not idx then return end

    if #self.views > 1 then
      table.remove(self.views, idx)
      self:remove_from_history(view)
      if view == self.active_view then
        local previous = self.views_history[#self.views_history]
        self:set_active_view(previous or self.views[idx] or self.views[#self.views])
        core.last_active_view = nil
      elseif core.last_active_view == view then
        core.last_active_view = nil
      end
    else
      local parent = self:get_parent_node(root)
      local is_a = (parent.a == self)
      local other = parent[is_a and "b" or "a"]
      if other:get_locked_size() then
        self.views = {}
        self.views_history = {}
        self:add_view(EmptyView())
      else
        parent:consume(other)
        local p = parent
        while p.type ~= "leaf" do
          p = p[is_a and "a" or "b"]
        end
        p:set_active_view(p.active_view)
      end
      core.last_active_view = nil
    end
  end
  view:try_close(do_close)
end


function Node:close_active_view(root)
  self:close_view(root, self.active_view)
end


function Node:add_view(view)
  assert(self.type == "leaf", "Tried to add view to non-leaf node")
  assert(not self.locked, "Tried to add view to locked node")
  if self.views[1] and self.views[1]:is(EmptyView) then
    self:remove_from_history(table.remove(self.views))
  end
  table.insert(self.views, view)
  self:set_active_view(view)
end


function Node:set_active_view(view)
  assert(self.type == "leaf", "Tried to set active view on non-leaf node")
  self.active_view = view
  self:remove_from_history(view)
  table.insert(self.views_history, view)
  core.set_active_view(view)
end


function Node:get_view_idx(view)
  for i, v in ipairs(self.views) do
    if v == view then return i end
  end
end


function Node:get_node_for_view(view)
  for _, v in ipairs(self.views) do
    if v == view then return self end
  end
  if self.type ~= "leaf" then
    return self.a:get_node_for_view(view) or self.b:get_node_for_view(view)
  end
end


function Node:get_unlocked_leaf()
  if self.type == "leaf" then
    return not self.locked and self or nil
  end
  return self.a:get_unlocked_leaf() or self.b:get_unlocked_leaf()
end


function Node:get_parent_node(root)
  if root.a == self or root.b == self then
    return root
  elseif root.type ~= "leaf" then
    return self:get_parent_node(root.a) or self:get_parent_node(root.b)
  end
end


function Node:get_children(t)
  t = t or {}
  for _, view in ipairs(self.views) do
    table.insert(t, view)
  end
  if self.a then self.a:get_children(t) end
  if self.b then self.b:get_children(t) end
  return t
end


-- The side of this split whose size the layout takes from its content rather
-- than from `divider`. It can be a whole subtree, e.g. the command view and
-- the status bar together.
function Node:get_locked_child()
  if self.a:get_locked_size() then return self.a end
  if self.b:get_locked_size() then return self.b end
end


function Node:is_resizable()
  local locked = self:get_locked_child()
  if not locked then return true end
  return locked.type == "leaf" and locked.active_view.resizable == true
end


function Node:get_divider_overlapping_point(px, py)
  if self.type ~= "leaf" then
    local p = 6
    local x, y, w, h = self:get_divider_rect()
    x, y = x - p, y - p
    w, h = w + p * 2, h + p * 2
    if px > x and py > y and px < x + w and py < y + h then
      return self
    end
    return self.a:get_divider_overlapping_point(px, py)
        or self.b:get_divider_overlapping_point(px, py)
  end
end


function Node:get_tab_overlapping_point(px, py)
  if not self:should_show_tabs()
    then return nil
  end
  return self.tab_bar:get_tab_overlapping_point(px, py)
end


function Node:get_child_overlapping_point(x, y)
  local child
  if self.type == "leaf" then
    return self
  elseif self.type == "hsplit" then
    child = (x < self.b.position.x) and self.a or self.b
  elseif self.type == "vsplit" then
    child = (y < self.b.position.y) and self.a or self.b
  end
  return child:get_child_overlapping_point(x, y)
end


function Node:get_divider_rect()
  local x, y = self.position.x, self.position.y
  if self.type == "hsplit" then
    return x + self.a.size.x, y, style.divider_size, self.size.y
  elseif self.type == "vsplit" then
    return x, y + self.a.size.y, self.size.x, style.divider_size
  end
end


function Node:get_locked_size()
  if self.type == "leaf" then
    if self.locked then
      local size = self.active_view.size
      return size.x, size.y
    end
  else
    local x1, y1 = self.a:get_locked_size()
    local x2, y2 = self.b:get_locked_size()
    if x1 and x2 then
      local dsx = (x1 < 1 or x2 < 1) and 0 or style.divider_size
      local dsy = (y1 < 1 or y2 < 1) and 0 or style.divider_size
      return x1 + x2 + dsx, y1 + y2 + dsy
    end
  end
end


local function copy_position_and_size(dst, src)
  dst.position.x, dst.position.y = src.position.x, src.position.y
  dst.size.x, dst.size.y = src.size.x, src.size.y
end


-- Calculating the sizes is the same for hsplits and vsplits, except the x/y
-- axis are swapped; this function lets us use the same code for both
local function calc_split_sizes(self, x, y, x1, x2)
  local n
  local ds = (x1 and x1 < 1 or x2 and x2 < 1) and 0 or style.divider_size
  if x1 then
    n = x1 + ds
  elseif x2 then
    n = self.size[x] - x2
  else
    n = math.floor(self.size[x] * self.divider)
  end
  self.a.position[x] = self.position[x]
  self.a.position[y] = self.position[y]
  self.a.size[x] = n - ds
  self.a.size[y] = self.size[y]
  self.b.position[x] = self.position[x] + n
  self.b.position[y] = self.position[y]
  self.b.size[x] = self.size[x] - n
  self.b.size[y] = self.size[y]
end


function Node:update_layout()
  if self.type == "leaf" then
    local av = self.active_view
    if self:should_show_tabs() then
      local tb = self.tab_bar
      local th = tb:get_height()
      tb.position.x, tb.position.y = self.position.x, self.position.y
      tb.size.x, tb.size.y = self.size.x, th
      av.position.x, av.position.y = self.position.x, self.position.y + th
      av.size.x, av.size.y = self.size.x, self.size.y - th
    else
      copy_position_and_size(av, self)
    end
  else
    local x1, y1 = self.a:get_locked_size()
    local x2, y2 = self.b:get_locked_size()
    if self.type == "hsplit" then
      calc_split_sizes(self, "x", "y", x1, x2)
    elseif self.type == "vsplit" then
      calc_split_sizes(self, "y", "x", y1, y2)
    end
    self.a:update_layout()
    self.b:update_layout()
  end
end


function Node:update()
  if self.type == "leaf" then
    if self:should_show_tabs() then
      self.tab_bar:update()
    end
    for _, view in ipairs(self.views) do
      view:update()
    end
  else
    self.a:update()
    self.b:update()
  end
end


function Node:draw()
  if self.type == "leaf" then
    if self:should_show_tabs() then
      self.tab_bar:draw()
    end
    local pos, size = self.active_view.position, self.active_view.size
    core.push_clip_rect(pos.x, pos.y, size.x + pos.x % 1, size.y + pos.y % 1)
    self.active_view:draw()
    core.pop_clip_rect()
  else
    local x, y, w, h = self:get_divider_rect()
    renderer.draw_rect(x, y, w, h, style.divider)
    self:propagate("draw")
  end
end



local RootView = View:extend()

-- Priorities for built-in overlays
RootView.OVERLAY_POPUP = 100
RootView.OVERLAY_MENU = 200

function RootView:new()
  RootView.super.new(self)
  self.root_node = Node()
  self.deferred_draws = {}
  self.overlays = {}
  self.mouse = { x = 0, y = 0 }
  self.context_menu = ContextMenu()
  self:add_overlay(self.context_menu, RootView.OVERLAY_MENU)
end


function RootView:defer_draw(fn, ...)
  table.insert(self.deferred_draws, 1, { fn = fn, ... })
end


-- Overlays are persistent floating UI that takes input (menus, popups).
-- Passive drawing of a view (for example tooltips) use `defer_draw` instead.
--
-- Overlays get input before the node tree, are updated after it, and are drawn
-- after it and after deferred draws, in priority order, highest on top.
--
-- An overlay must implement `is_active()`, inactive overlays are skipped. All
-- other methods are optional. Input handlers return true to consume the event.
function RootView:add_overlay(overlay, priority)
  assert(type(overlay.is_active) == "function", "overlay must implement is_active()")
  assert(type(priority) == "number", "overlay priority must be a number")
  local idx = #self.overlays + 1
  for i, entry in ipairs(self.overlays) do
    assert(entry.overlay ~= overlay, "overlay already added")
    if entry.priority > priority and idx > #self.overlays then
      idx = i
    end
  end
  table.insert(self.overlays, idx, { overlay = overlay, priority = priority })
end


function RootView:remove_overlay(overlay)
  for i, entry in ipairs(self.overlays) do
    if entry.overlay == overlay then
      table.remove(self.overlays, i)
      return
    end
  end
  assert(false, "overlay was not added")
end


-- Whether an overlay captures a point. If it returns true, the input is consumed.
local function captures_point(overlay, x, y)
  return overlay.captures_point and overlay:captures_point(x, y)
end


function RootView:is_pointer_captured()
  for _, entry in ipairs(self.overlays) do
    local overlay = entry.overlay
    if overlay:is_active() and captures_point(overlay, self.mouse.x, self.mouse.y) then
      return true
    end
  end
  return false
end


local function dispatch(self, method, ...)
  for i = #self.overlays, 1, -1 do
    local overlay = self.overlays[i].overlay
    if overlay[method] and overlay:is_active() and overlay[method](overlay, ...) then
      return true
    end
  end
  return false
end


function RootView:get_active_node()
  return self.root_node:get_node_for_view(core.active_view)
end


function RootView:open_doc(doc)
  local node = self:get_active_node()
  if node.locked and core.last_active_view then
    core.set_active_view(core.last_active_view)
    node = self:get_active_node()
  end
  if node.locked then
    node = assert(self.root_node:get_unlocked_leaf(), "Cannot find a node to open the doc on")
    core.set_active_view(node.active_view)
  end
  for i, view in ipairs(node.views) do
    if view.doc == doc and view:is(DocView) then
      node:set_active_view(node.views[i])
      return view
    end
  end
  local view = DocView(doc)
  node:add_view(view)
  self.root_node:update_layout()
  view:scroll_to_line(view.doc:get_selection(), true, true)
  return view
end


function RootView:on_key_pressed(...)
  return dispatch(self, "on_key_pressed", ...)
end


function RootView:on_mouse_pressed(button, x, y, clicks)
  if dispatch(self, "on_mouse_pressed", button, x, y, clicks) then
    return
  end

  local div = self.root_node:get_divider_overlapping_point(x, y)
  if div and div:is_resizable() then
    self.dragged_divider = div
    return
  end

  local node = self.root_node:get_child_overlapping_point(x, y)
  local menu_target
  if node:should_show_tabs() and node.tab_bar:overlaps_point(x, y) then
    menu_target = node.tab_bar
    node.tab_bar:on_mouse_pressed(button, x, y, clicks)
  else
    menu_target = node.active_view
    core.set_active_view(node.active_view)
    node.active_view:on_mouse_pressed(button, x, y, clicks)
  end
  if button == "right" then
    local items = ContextMenu.collect_items(menu_target, x, y)
    if items then self.context_menu:open(items, menu_target, x, y) end
  end
end


function RootView:on_mouse_released(button, x, y, ...)
  if self.dragged_divider then
    self.dragged_divider = nil
  end
  if dispatch(self, "on_mouse_released", button, x, y, ...) then
    return
  end
  self.root_node:on_mouse_released(button, x, y, ...)
end


function RootView:on_mouse_moved(x, y, dx, dy)
  if self.dragged_divider then
    local node = self.dragged_divider
    local axis = node.type == "hsplit" and "x" or "y"
    local delta = axis == "x" and dx or dy
    local locked = node:get_locked_child()
    if locked then
      local view = locked.active_view
      local sign = (locked == node.a) and 1 or -1
      view:set_target_size(axis, view.size[axis] + delta * sign)
    else
      node.divider = node.divider + delta / node.size[axis]
      node.divider = common.clamp(node.divider, 0.01, 0.99)
    end
    return
  end

  self.mouse.x, self.mouse.y = x, y

  for i = #self.overlays, 1, -1 do
    local overlay = self.overlays[i].overlay
    if overlay:is_active() then
      if overlay.on_mouse_moved then overlay:on_mouse_moved(x, y) end
      if captures_point(overlay, x, y) then
        system.set_cursor("arrow")
        return
      end
    end
  end

  self.root_node:on_mouse_moved(x, y, dx, dy)

  local node = self.root_node:get_child_overlapping_point(x, y)
  local div = self.root_node:get_divider_overlapping_point(x, y)
  if div and div:is_resizable() then
    system.set_cursor(div.type == "hsplit" and "sizeh" or "sizev")
  elseif node:should_show_tabs() and node.tab_bar:overlaps_point(x, y) then
    system.set_cursor("arrow")
  else
    system.set_cursor(node.active_view.cursor)
  end
end


function RootView:on_mouse_wheel(...)
  if dispatch(self, "on_mouse_wheel", ...) then
    return
  end
  local x, y = self.mouse.x, self.mouse.y
  local node = self.root_node:get_child_overlapping_point(x, y)
  if node:should_show_tabs() and node.tab_bar:overlaps_point(x, y) then
    node.tab_bar:on_mouse_wheel(...)
  else
    node.active_view:on_mouse_wheel(...)
  end
end


function RootView:on_text_input(...)
  if dispatch(self, "on_text_input", ...) then
    return
  end
  core.active_view:on_text_input(...)
end


function RootView:update()
  copy_position_and_size(self.root_node, self)
  self.root_node:update()
  self.root_node:update_layout()
  for _, entry in ipairs(self.overlays) do
    local overlay = entry.overlay
    if overlay.update and overlay:is_active() then
      overlay:update()
    end
  end
end


function RootView:draw()
  self.root_node:draw()
  while #self.deferred_draws > 0 do
    local t = table.remove(self.deferred_draws)
    t.fn(table.unpack(t))
  end
  for _, entry in ipairs(self.overlays) do
    if entry.overlay.draw and entry.overlay:is_active() then
      entry.overlay:draw()
    end
  end
end


return RootView
