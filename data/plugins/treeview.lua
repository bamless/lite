local core = require "core"
local common = require "core.common"
local command = require "core.command"
local config = require "core.config"
local keymap = require "core.keymap"
local style = require "core.style"
local View = require "core.view"

config.treeview_size = 200

local TreeView = View:extend()

function TreeView:new()
  TreeView.super.new(self)
  self.scrollable = true
  self.visible = true
  self.init_size = true
  self.resizable = true
  self.rows_by_filename = {}
  self:set_project(core.project)
end


function TreeView:set_project(project)
  self.project = project
  self.expanded = {}  -- by filename, so that it outlives the directory
  self.acquired = {}
  self.rows = nil
  self.hovered_item = nil
  self.scroll.to.y = 0
end


function TreeView:set_target_size(axis, value)
  if axis ~= "x" then return end
  local max = core.root_view.size.x / 2
  -- the drag is in real pixels, the setting is not
  config.treeview_size = common.clamp(value, style.padding.x * 3, max) / style.scale
  -- Take the width immediately instead of animating towards it on mouse resize
  self.size.x = config.treeview_size * style.scale
end


function TreeView:on_scale_change()
  for _, item in pairs(self.rows_by_filename) do
    item.width = nil
  end
  self.rows = nil
end


function TreeView:get_name()
  return "Project"
end


function TreeView:get_item_height()
  return style.font:get_height() + style.padding.y
end


function TreeView:get_abs_filename(item)
  item.abs_filename = item.abs_filename or system.absolute_path(item.filename)
  return item.abs_filename
end


function TreeView:get_item_width(item)
  if not item.width then
    local icon_width = style.icon_font:get_width("D")
    local spacing = style.font:get_width(" ") * 2
    item.width = item.depth * style.padding.x + style.padding.x * 2 + icon_width
      + spacing + style.font:get_width(item.name) + style.padding.x
  end
  return item.width
end


function TreeView:rebuild_rows()
  local project = self.project
  local rows, by_filename, visited = {}, {}, {}
  local width = 0

  local function add_row(filename, type, depth)
    local item = self.rows_by_filename[filename]
    if not item or item.type ~= type then
      item = { filename = filename, name = common.basename(filename), type = type, depth = depth }
    end
    item.expanded = type == "dir" and self.expanded[filename]
    by_filename[filename] = item
    table.insert(rows, item)
    width = math.max(width, self:get_item_width(item))
  end

  local function visit(dir, depth)
    visited[dir] = true
    if not self.acquired[dir] then project:acquire(dir) end
    for _, child in ipairs(dir.dirs or {}) do
      add_row(child.filename, "dir", depth)
      if self.expanded[child.filename] then visit(child, depth + 1) end
    end
    for _, filename in ipairs(dir.files or {}) do
      add_row(filename, "file", depth)
    end
  end

  visit(project.root, 0)

  for dir in pairs(self.acquired) do
    if not visited[dir] then project:release(dir) end
  end
  self.acquired = visited

  self.rows, self.rows_by_filename, self.rows_width = rows, by_filename, width
  self.rows_version = project.version
  if self.hovered_item then
    self.hovered_item = by_filename[self.hovered_item.filename]
  end
end


function TreeView:get_rows()
  if self.project ~= core.project then self:set_project(core.project) end
  if not self.rows or self.rows_version ~= self.project.version then
    self:rebuild_rows()
  end
  return self.rows
end


function TreeView:get_scrollable_size()
  return #self:get_rows() * self:get_item_height() + style.padding.y * 2
end


function TreeView:get_h_scrollable_size()
  self:get_rows()
  return self.rows_width
end


function TreeView:get_item_overlapping_point(px, py)
  local pos, size = self.position, self.size
  if px <= pos.x or py <= pos.y or px > pos.x + size.x or py > pos.y + size.y then
    return nil
  end
  local _, oy = self:get_content_offset()
  local i = math.ceil((py - oy - style.padding.y) / self:get_item_height())
  return self:get_rows()[i]
end


function TreeView:on_mouse_moved(px, py, ...)
  TreeView.super.on_mouse_moved(self, px, py, ...)
  self.hovered_item = not self:pointer_on_scrollbar()
    and self:get_item_overlapping_point(px, py) or nil
end


function TreeView:on_mouse_pressed(button, x, y, clicks)
  if TreeView.super.on_mouse_pressed(self, button, x, y, clicks) then
    return true -- a scrollbar drag
  end

  if button ~= "left" or not self.hovered_item then
    return
  elseif self.hovered_item.type == "dir" then
    local filename = self.hovered_item.filename
    self.expanded[filename] = not self.expanded[filename] or nil
    self.rows = nil
  else
    core.try(function()
      core.root_view:open_doc(core.open_doc(self.hovered_item.filename))
    end)
  end
end


-- -----------------------------------------------------------------------------
-- Filesystem helpers
-- -----------------------------------------------------------------------------


local function each_ancestor(path)
  return coroutine.wrap(function()
    local i = 1
    while true do
      local j = path:find("[\\/]", i)
      if not j then break end
      if j > 1 then coroutine.yield(path:sub(1, j - 1)) end
      i = j + 1
    end
    coroutine.yield(path)
  end)
end


-- Like `mkdir -p`
local function mkdir_parent(path)
  if path == "." or path == "" then return true end
  local info = system.get_file_info(path)
  if info then
    if info.type == "dir" then return true end
    return nil, string.format("\"%s\" exists and is not a directory", path)
  end
  local ok, err = mkdir_parent(common.dirname(path))
  if not ok then return nil, err end
  ok, err = system.mkdir(path)
  if not ok then return nil, string.format("%s: %s", path, err) end
  return true
end


local function is_real_dir(info)
  return info and info.type == "dir" and not info.symlink
end


local function remove_recursive(path)
  local info = system.get_file_info(path)
  if is_real_dir(info) then
    for _, name in ipairs(system.list_dir(path) or {}) do
      local ok, err = remove_recursive(path .. PATHSEP .. name)
      if not ok then return nil, err end
    end
    return system.rmdir(path)
  end
  return os.remove(path)
end


local function count_entries(path)
  local n = 0
  for _, name in ipairs(system.list_dir(path) or {}) do
    local child = path .. PATHSEP .. name
    n = n + 1
    if is_real_dir(system.get_file_info(child)) then
      n = n + count_entries(child)
    end
  end
  return n
end


local function docs_under(path)
  local abs = system.absolute_path(path)
  local res = {}
  if not abs then return res end
  for _, doc in ipairs(core.docs) do
    local doc_abs = doc.filename and system.absolute_path(doc.filename)
    if doc_abs and (doc_abs == abs or doc_abs:sub(1, #abs + 1) == abs .. PATHSEP) then
      table.insert(res, { doc = doc, suffix = doc_abs:sub(#abs + 1) })
    end
  end
  return res
end


local function shell_quote(str)
  return "'" .. str:gsub("'", "'\\''") .. "'"
end


-- -----------------------------------------------------------------------------
-- File operations
-- -----------------------------------------------------------------------------


function TreeView:expand_to(path)
  for dir in each_ancestor(path) do
    self.expanded[dir] = true
  end
  self.rows = nil
end


local function prompt_new_entry(label, dir, create)
  core.command_view:set_text(dir == "." and "" or dir .. PATHSEP)
  core.command_view:enter(label, function(path)
    path = path:gsub("[\\/]+$", "")
    if path == "" then return end
    if system.get_file_info(path) then
      core.error("\"%s\" already exists", path)
      return
    end
    create(path)
    core.project:invalidate(common.dirname(path))
  end, common.path_suggest)
end


function TreeView:new_file(dir)
  prompt_new_entry("New File", dir, function(path)
    local ok, err = mkdir_parent(common.dirname(path))
    if not ok then core.error("Could not create \"%s\": %s", path, err) return end
    local doc = core.open_doc()
    core.root_view:open_doc(doc)
    doc:save(path)
    self:expand_to(common.dirname(path))
    core.log("Created \"%s\"", path)
  end)
end


function TreeView:new_folder(dir)
  prompt_new_entry("New Folder", dir, function(path)
    local ok, err = mkdir_parent(path)
    if not ok then core.error("Could not create \"%s\": %s", path, err) return end
    self:expand_to(common.dirname(path))
    core.log("Created folder \"%s\"", path)
  end)
end


function TreeView:rename(item)
  local old = item.filename
  core.command_view:set_text(old, true)
  core.command_view:enter("Rename", function(new)
    new = new:gsub("[\\/]+$", "")
    if new == "" or new == old then return end
    if system.get_file_info(new) then
      core.error("\"%s\" already exists", new)
      return
    end

    local docs = docs_under(old)

    local ok, err = mkdir_parent(common.dirname(new))
    if ok then ok, err = os.rename(old, new) end
    if not ok then
      core.error("Could not rename \"%s\": %s", old, err)
      return
    end

    for _, entry in ipairs(docs) do
      entry.doc.filename = new .. entry.suffix
      entry.doc:reset_syntax()
    end

    -- carry over openness under the filetree being renamed
    local expanded = {}
    for filename in pairs(self.expanded) do
      if filename == old or filename:sub(1, #old + 1) == old .. PATHSEP then
        table.insert(expanded, filename)
      end
    end
    for _, filename in ipairs(expanded) do
      self.expanded[filename] = nil
      self:expand_to(new .. filename:sub(#old + 1))
    end
    self:expand_to(common.dirname(new))

    core.project:invalidate(common.dirname(old))
    core.project:invalidate(common.dirname(new))
    core.log("Renamed \"%s\" to \"%s\"", old, new)
  end, common.path_suggest)
end


-- TODO: ask about the dirty docs one after the other instead of leaving them
--       open (?)
function TreeView:delete(item)
  local path = item.filename
  local msg
  if item.type == "dir" then
    local n = count_entries(path)
    msg = n == 0 and string.format("Delete the empty folder \"%s\"?", path)
      or string.format("Delete the folder \"%s\" and the %d entr%s inside it?",
        path, n, n == 1 and "y" or "ies")
  else
    msg = string.format("Delete \"%s\"?", path)
  end
  if not system.show_confirm_dialog("Delete", msg) then return end

  -- close the views of what is about to go, but don't throw away unsaved
  -- changes: those docs stay open and can still be saved somewhere
  local root = core.root_view.root_node
  local kept = 0
  for _, entry in ipairs(docs_under(path)) do
    if entry.doc:is_dirty() then
      kept = kept + 1
    else
      for _, view in ipairs(core.get_views_referencing_doc(entry.doc)) do
        local node = root:get_node_for_view(view)
        if node then node:close_view(root, view) end
      end
    end
  end

  local ok, err = remove_recursive(path)
  core.project:invalidate(common.dirname(path))
  if not ok then
    core.error("Could not delete \"%s\": %s", path, err)
    return
  end
  core.log("Deleted \"%s\"", path)
  if kept > 0 then
    core.log("Left %d tab%s with unsaved changes open", kept,
      kept == 1 and "" or "s")
  end
end


local function open_item(path)
  local abs = system.absolute_path(path)
  if not abs then return end
  if PLATFORM == "Windows" then
    system.exec(string.format('explorer /select,"%s"', abs))
  elseif PLATFORM == "Mac OS X" then
    system.exec("open -R " .. shell_quote(abs))
  else
    local info = system.get_file_info(abs)
    local dir = info and info.type == "dir" and abs or common.dirname(abs)
    system.exec("xdg-open " .. shell_quote(dir))
  end
end


-- -----------------------------------------------------------------------------
-- Context menu
-- -----------------------------------------------------------------------------


function TreeView:get_context_menu(x, y)
  if self:pointer_on_scrollbar() then return nil end
  local item = self:get_item_overlapping_point(x, y)

  -- a click below the last entry is about the project root
  local dir = not item and "."
    or item.type == "dir" and item.filename
    or common.dirname(item.filename)

  local items = {
    { text = "New File",   fn = function() self:new_file(dir) end },
    { text = "New Folder", fn = function() self:new_folder(dir) end },
  }

  if item then
    table.insert(items, { divider = true })
    table.insert(items, { text = "Rename", fn = function() self:rename(item) end })
    table.insert(items, { text = "Delete", fn = function() self:delete(item) end })
    table.insert(items, { divider = true })
    table.insert(items, { text = "Copy Path",
      fn = function() system.set_clipboard(self:get_abs_filename(item)) end })
    table.insert(items, { text = "Copy Relative Path",
      fn = function() system.set_clipboard(item.filename) end })
  end
  table.insert(items, { divider = true })

  local open_label = (not item or item.type == "dir")
    and "Open in File Manager" or "Open Containing Folder"
  table.insert(items, { text = open_label,
    fn = function() open_item(item and item.filename or ".") end })
  return items
end


function TreeView:update()
  -- update width
  local dest = self.visible and config.treeview_size * style.scale or 0
  if self.init_size then
    self.size.x = dest
    self.init_size = false
  else
    self:move_towards(self.size, "x", dest)
  end

  if core.root_view:is_pointer_captured() then
    self.hovered_item = nil
  end

  TreeView.super.update(self)
end


function TreeView:draw()
  self:draw_background(style.background2)

  local icon_width = style.icon_font:get_width("D")
  local spacing = style.font:get_width(" ") * 2

  local doc = core.active_view.doc
  local active_filename = doc and system.absolute_path(doc.filename or "")

  local rows = self:get_rows()
  local ox, oy = self:get_content_offset()
  local w, h = self.size.x, self:get_item_height()
  local top = oy + style.padding.y
  local first = math.max(1, math.floor((self.position.y - top) / h) + 1)
  local last = math.min(#rows, math.ceil((self.position.y + self.size.y - top) / h))

  for i = first, last do
    local item = rows[i]
    local x, y = ox, top + (i - 1) * h
    local color = style.text

    -- highlight active_view doc
    if active_filename and self:get_abs_filename(item) == active_filename then
      color = style.accent
    end

    -- hovered item background
    if item == self.hovered_item then
      renderer.draw_rect(x, y, w, h, style.line_highlight)
      color = style.accent
    end

    -- icons
    x = x + item.depth * style.padding.x + style.padding.x
    if item.type == "dir" then
      local icon1 = item.expanded and "-" or "+"
      local icon2 = item.expanded and "D" or "d"
      common.draw_text(style.icon_font, color, icon1, nil, x, y, 0, h)
      x = x + style.padding.x
      common.draw_text(style.icon_font, color, icon2, nil, x, y, 0, h)
      x = x + icon_width
    else
      x = x + style.padding.x
      common.draw_text(style.icon_font, color, "f", nil, x, y, 0, h)
      x = x + icon_width
    end

    -- text
    x = x + spacing
    x = common.draw_text(style.font, color, item.name, nil, x, y, 0, h)
  end

  self:draw_scrollbar()
end


-- init
local view = TreeView()
local node = core.root_view:get_active_node()
node:split("left", view, true)

-- register commands and keymap
command.add(nil, {
  ["treeview:toggle"] = function()
    view.visible = not view.visible
  end,
})

keymap.add { ["ctrl+\\"] = "treeview:toggle" }
