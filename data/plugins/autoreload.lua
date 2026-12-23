local core = require "core"
local common = require "core.common"
local dirwatch = require "core.dirwatch"
local Doc = require "core.doc"


-- What each doc's file looked like when it was last loaded or saved.
local known = setmetatable({}, { __mode = "k" })
local watches = {}


local function update_known(doc)
  known[doc] = system.get_file_info(doc.filename)
end


local function reload_doc(doc)
  update_known(doc)

  local text
  local fp, err = io.open(doc.filename, "r")
  if fp then
    text, err = fp:read("*a")
    fp:close()
  end
  if not text then
    core.error("Could not reload doc \"%s\": %s", doc:get_name(), err)
    return
  end

  local sel = { doc:get_selection() }
  doc:remove(1, 1, math.huge, math.huge)
  doc:insert(1, 1, text:gsub("\r", ""):gsub("\n$", ""))
  doc:set_selection(table.unpack(sel))

  doc:clean()
  core.log_quiet("Auto-reloaded doc \"%s\"", doc:get_name())
end


local function check_doc(doc)
  local info = system.get_file_info(doc.filename)
  local old = known[doc]
  if not info or info.type ~= "file" or old and old.modified == info.modified
     and old.size == info.size then
    return
  end
  if doc:is_dirty() then
    known[doc] = info
    core.error("\"%s\" changed on disk, keeping your unsaved edits", doc:get_name())
  else
    reload_doc(doc)
  end
end


local function watch_doc(doc)
  -- TODO: for a symlink this watches its target, so replacing the link itself
  --       goes unnoticed
  local path = system.absolute_path(doc.filename)
  if not path then
    local dir = common.dirname(doc.filename)
    path = (system.absolute_path(dir) or dir) .. PATHSEP .. common.basename(doc.filename)
  end
  local name = common.basename(path)

  -- the parent, as editors often save by replacing the file
  local watch = dirwatch.watch(common.dirname(path), function(changes)
    if not changes or not next(changes) or changes[name] then
      check_doc(doc)
    end
  end, { files = true })
  watches[doc] = { filename = doc.filename, watch = watch }
  check_doc(doc)
end


-- Docs are opened, renamed and closed from many places, so compare instead of
-- hooking all of them. All of it happens while the main loop is awake.
core.add_thread(function()
  while true do
    local open = {}
    for _, doc in ipairs(core.docs) do
      open[doc] = true
      local watched = watches[doc]
      if doc.filename ~= (watched and watched.filename) then
        if watched then watched.watch:close() end
        watch_doc(doc)
      end
    end
    for doc, watched in pairs(watches) do
      if not open[doc] then
        watched.watch:close()
        watches[doc] = nil
      end
    end
    coroutine.yield(core.WHEN_AWAKE)
  end
end)


local load = Doc.load
local save = Doc.save

Doc.load = function(self, ...)
  local res = load(self, ...)
  update_known(self)
  return res
end

Doc.save = function(self, ...)
  local res = save(self, ...)
  update_known(self)
  return res
end
