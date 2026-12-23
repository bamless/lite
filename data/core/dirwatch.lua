local core = require "core"
local config = require "core.config"
local native = require "watcher"

local dirwatch = {}

local by_path = {}
local by_id = {}
local polled = {} -- Entries without a native watch.
local signalled = false
local logged_fallback = false

local UNKNOWN = {}


local function add_native(entry)
  local id, err = native.add(entry.path)
  if not id then return false, err end
  entry.id = id
  by_id[id] = by_id[id] or {}
  table.insert(by_id[id], entry)
  polled[entry] = nil
  return true
end


local function remove_native(entry)
  local id = entry.id
  if not id then return end
  entry.id = nil
  local entries = by_id[id]
  for i, e in ipairs(entries) do
    if e == entry then table.remove(entries, i) break end
  end
  if #entries == 0 then
    by_id[id] = nil
    native.remove(id)
  end
end


local function add_watch(entry)
  local ok, err = add_native(entry)
  if ok then return end

  local info = system.get_file_info(entry.path)
  entry.modified = info and info.modified
  entry.checked = os.time()
  polled[entry] = true
  core.wake_thread("dirwatch_poll")

  if info and not logged_fallback then
    logged_fallback = true
    core.log_quiet("Polling directories that can't be watched, such as \"%s\": %s",
      entry.path, err)
  end
end


local function notify(entry, changes)
  local structural = changes == UNKNOWN
  if not structural then
    for _, kind in pairs(changes) do
      if kind ~= "modify" then structural = true break end
    end
  end

  -- callbacks may open and close watches
  local watches = {}
  for watch in pairs(entry.watches) do table.insert(watches, watch) end
  for _, watch in ipairs(watches) do
    if not watch.closed and (structural or watch.files) then
      core.try(watch.fn, changes ~= UNKNOWN and changes or nil)
    end
  end
end


local function drain()
  local changed = {}

  for id, kind, name in native.poll do
    if kind == "overflow" then
      core.log_quiet("Lost filesystem events, refreshing watched directories")
      for _, entry in pairs(by_path) do changed[entry] = UNKNOWN end
    end

    local entries = by_id[id] or {}
    if kind == "invalid" then
      by_id[id] = nil
      for _, entry in ipairs(entries) do
        entry.id = nil
        add_watch(entry)
      end
    end

    for _, entry in ipairs(entries) do
      if kind == "invalid" or not name then
        changed[entry] = UNKNOWN
      elseif changed[entry] ~= UNKNOWN then
        local names = changed[entry] or {}
        changed[entry] = names
        if kind ~= "modify" or not names[name] then names[name] = kind end
      end
    end
  end

  return changed
end


core.add_thread(function()
  while true do
    while not signalled do coroutine.yield(math.huge) end
    -- waiting both batches events and limits how often a
    -- busy directory wakes the main loop.
    coroutine.yield(config.watch_batch_interval)
    signalled = false
    for entry, changes in pairs(drain()) do
      notify(entry, changes)
    end
  end
end, "dirwatch")


local function poll_entry(entry)
  local info = system.get_file_info(entry.path)
  if info and add_native(entry) then
    notify(entry, UNKNOWN)
    return
  end

  local modified = info and info.modified
  -- a timestamp close to the last check may hide a later change, as some
  -- platforms only have whole seconds
  local changed = modified ~= entry.modified
    or modified and modified > entry.checked - 2
  entry.modified = modified
  entry.checked = os.time()
  -- content changes don't show in the directory's own timestamp
  notify(entry, changed and UNKNOWN or {})
end


core.add_thread(function()
  local slice = core.time_slice()
  while true do
    coroutine.yield(next(polled) and config.watch_poll_interval or math.huge)
    local entries = {}
    for entry in pairs(polled) do table.insert(entries, entry) end
    for _, entry in ipairs(entries) do
      if polled[entry] then poll_entry(entry) end
      slice()
    end
  end
end, "dirwatch_poll")


function dirwatch.on_event()
  signalled = true
  core.wake_thread("dirwatch")
end


local Watch = {}
Watch.__index = Watch

-- Calls `fn(changes)` when the direct children of a directory change. `changes`
-- maps names to "create", "delete" or "modify", and is nil when anything may
-- have changed. `fn` must not yield.
--
-- Options:
--  - files: also report changes to the contents of files. Where the directory
--    has to be polled, `fn` is called on every poll, with an empty table if
--    the directory itself hasn't changed.
function dirwatch.watch(path, fn, options)
  path = system.absolute_path(path) or path
  local entry = by_path[path]
  if not entry then
    entry = { path = path, watches = {} }
    by_path[path] = entry
    add_watch(entry)
  end
  local watch = setmetatable({
    entry = entry,
    fn = fn,
    files = options and options.files,
  }, Watch)
  entry.watches[watch] = true
  return watch
end


function Watch:close()
  if self.closed then return end
  self.closed = true
  local entry = self.entry
  entry.watches[self] = nil
  if not next(entry.watches) then
    remove_native(entry)
    polled[entry] = nil
    by_path[entry.path] = nil
  end
end


return dirwatch
