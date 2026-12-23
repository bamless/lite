local core = require "core"
local common = require "core.common"
local config = require "core.config"
local dirwatch = require "core.dirwatch"
local Object = require "core.object"


-- The files and directories of the project. A directory is only listed once
-- something needs it, and is watched for as long as it does:
--
-- * `project:acquire(dir)` loads one directory and keeps it up to date, until
--   `project:release(dir)`.
-- * `project:index()` does so for the whole project.
--
-- All filenames are relative to the project, which is the working directory.
local Project = Object:extend()


local function new_dir(filename, parent, info)
  return {
    filename = filename,
    inode = info and info.inode,
    -- Reached through a symlink. Indexing skips these.
    external = parent and (parent.external or info.symlink) or false,
    refs = 0,
  }
end


local function new_queue()
  return { first = 1, last = 0 }
end


local function push(queue, item)
  queue.last = queue.last + 1
  queue[queue.last] = item
end


local function pop(queue)
  if queue.first > queue.last then return nil end
  local item = queue[queue.first]
  queue[queue.first] = nil
  queue.first = queue.first + 1
  return item
end


function Project:new(path)
  self.path = path
  self.root = new_dir(".")
  self.dirs = { ["."] = self.root }
  self.version = 0
  self.reloads = 0  -- changes when files listed before may be gone
  self.file_count = 0
  self.index_requested = false
  self.indexing = false
  self.closed = false
  self.refresh_queue = new_queue()
  self.index_queue = new_queue()
end


local function is_wanted(dir)
  return not dir.detached and (dir.refs > 0 or dir.indexed)
end


local function refresh_soon(self, dir)
  if not is_wanted(dir) or dir.refreshing_soon then return end
  dir.dirty = true
  dir.refreshing_soon = true
  push(self.refresh_queue, dir)
  core.wake_thread("project")
end


local function watch(self, dir)
  if dir.watch then return end
  dir.watch = dirwatch.watch(dir.filename, function() refresh_soon(self, dir) end)
end


local function is_current(dir)
  return dir.watch ~= nil and dir.listed_watch == dir.watch
end


local function unwatch(dir)
  if dir.watch then dir.watch:close() end
  dir.watch = nil
end


local function detach(self, dir)
  dir.detached = true
  unwatch(dir)
  self.dirs[dir.filename] = nil
  if dir.files then self.reloads = self.reloads + 1 end
  if dir.files and not dir.external then
    self.file_count = self.file_count - #dir.files
  end
  for _, child in ipairs(dir.dirs or {}) do detach(self, child) end
end


local function index_dir(self, dir)
  if dir.indexed or dir.external then return end
  dir.indexed = true
  if not dir.watch then
    dir.dirty = true
    push(self.index_queue, dir)
    core.wake_thread("project")
  else
    for _, child in ipairs(dir.dirs or {}) do index_dir(self, child) end
  end
end


local function same_items(a, b)
  if not a or #a ~= #b then return false end
  for i, item in ipairs(a) do
    if item ~= b[i] then return false end
  end
  return true
end


local function publish(self, dir, dirs, files)
  if not (same_items(dir.dirs, dirs) and same_items(dir.files, files)) then
    if not dir.external then
      self.file_count = self.file_count + #files - #(dir.files or {})
    end
    if dir.files then self.reloads = self.reloads + 1 end
    dir.dirs, dir.files = dirs, files
    self.version = self.version + 1
    core.request_redraw()
  end
  if dir.indexed then
    for _, child in ipairs(dirs) do index_dir(self, child) end
  end
end


local function compare_dirs(a, b)
  return a.filename < b.filename
end


-- TODO: when the watcher names what changed, only those entries need a stat
local function refresh(self, dir, slice)
  dir.dirty = false
  dir.refreshing_soon = false

  watch(self, dir)
  local current_watch = dir.watch

  local names = system.list_dir(dir.filename)
  if not names then
    dir.listed_watch = current_watch
    -- deleted, in which case the parent is about to drop it, or unreadable.
    -- Publishing what we had still gets its subdirectories indexed.
    return publish(self, dir, dir.dirs or {}, dir.files or {})
  end

  local old = {}
  for _, child in ipairs(dir.dirs or {}) do old[child.filename] = child end

  local dirs, files = {}, {}
  local prefix = dir.filename == "." and "" or dir.filename .. PATHSEP
  local size_limit = config.file_size_limit * 10e5
  for _, name in ipairs(names) do
    if not common.match_pattern(name, config.ignore_files) then
      local filename = prefix .. name
      local info = system.get_file_info(filename)
      if not info then
        -- deleted since, or a dangling symlink
      elseif info.type == "dir" then
        -- Another directory moved into its place needs new watches all the way
        -- down, as the old ones followed the old directories.
        local child = old[filename]
        if not child or child.inode ~= info.inode then
          child = new_dir(filename, dir, info)
        end
        table.insert(dirs, child)
      elseif info.type == "file" and info.size < size_limit then
        table.insert(files, filename)
      end
    end
    slice()
    if self.closed or dir.detached then return end
  end

  table.sort(dirs, compare_dirs)
  table.sort(files)

  for _, child in ipairs(dirs) do
    if old[child.filename] == child then old[child.filename] = nil end
  end
  for _, child in pairs(old) do detach(self, child) end
  for _, child in ipairs(dirs) do self.dirs[child.filename] = child end

  dir.listed_watch = current_watch
  publish(self, dir, dirs, files)
end


local function next_dirty(self)
  for _, queue in ipairs { self.refresh_queue, self.index_queue } do
    for dir in pop, queue do
      if dir.dirty and is_wanted(dir) then return dir end
      dir.refreshing_soon = false
    end
  end
end


core.add_thread(function()
  local slice = core.time_slice()
  while true do
    local project = core.project
    local dir = next_dirty(project)
    if dir then
      refresh(project, dir, slice)
      slice()
    else
      if project.indexing then
        project.indexing = false
        core.request_redraw()
      end
      coroutine.yield(math.huge)
    end
  end
end, "project")


function Project:get_dir(filename)
  return self.dirs[filename]
end


function Project:acquire(dir)
  dir.refs = dir.refs + 1
  if dir.watch or dir.detached then return end
  watch(self, dir)
  refresh_soon(self, dir)
end


function Project:release(dir)
  assert(dir.refs > 0, "mismatched directory release and acquire")
  dir.refs = dir.refs - 1
  if not is_wanted(dir) then unwatch(dir) end
end


-- Refreshes a directory, or its closest loaded parent, without waiting for the
-- watcher. Meant to follow changes made by the editor.
function Project:invalidate(filename)
  local prefix = self.path:gsub("[/\\]$", "") .. PATHSEP
  if filename:sub(1, #prefix) == prefix then filename = filename:sub(#prefix + 1) end
  while true do
    local dir = self.dirs[filename]
    if dir and dir.dirs then return refresh_soon(self, dir) end
    if filename == "." then return end
    filename = common.dirname(filename)
  end
end


function Project:rescan()
  for _, dir in pairs(self.dirs) do refresh_soon(self, dir) end
end


function Project:index()
  if self.index_requested then return end
  self.index_requested = true
  self.indexing = true
  index_dir(self, self.root)
  core.wake_thread("project")
end


-- Iterates over the directories loaded so far, closest to the root first. Leaves
-- out those reached through symlinks.
function Project:each_loaded_dir()
  local queue = new_queue()
  push(queue, self.root)
  return function()
    for dir in pop, queue do
      if dir.files and not (dir.external or dir.detached) then
        for _, child in ipairs(dir.dirs) do push(queue, child) end
        return dir
      end
    end
  end
end


-- Iterates over all files, indexing the project if needed. Only for threads, as
-- it yields to wait for directories that aren't up to date yet. Stops early if
-- the project is closed.
function Project:each_file()
  self:index()
  local queue = new_queue()
  push(queue, self.root)
  local files, i = {}, 0
  return function()
    while not self.closed do
      i = i + 1
      if files[i] then return files[i] end

      local dir = pop(queue)
      if not dir then return nil end
      while not (is_current(dir) or dir.detached or self.closed) do
        coroutine.yield(0.01)
      end
      files, i = dir.files or {}, 0
      for _, child in ipairs(dir.dirs or {}) do
        if not child.external then push(queue, child) end
      end
    end
  end
end


function Project:close()
  self.closed = true
  detach(self, self.root)
end


return Project
