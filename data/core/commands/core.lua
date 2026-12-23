local core = require "core"
local common = require "core.common"
local command = require "core.command"
local keymap = require "core.keymap"
local FileMatcher = require "core.filematcher"
local LogView = require "core.logview"


local fullscreen = false
local active_matcher


core.add_thread(function()
  while true do
    local done = not active_matcher or active_matcher:run(core.slice_length())
    coroutine.yield(done and math.huge or nil)
  end
end, "find_file")


local function dir_suggest(text)
  local res = {}
  for _, path in ipairs(common.path_suggest(text)) do
    if path:sub(-1) == PATHSEP then table.insert(res, path) end
  end
  return res
end


local function shell_quote(str)
  if PLATFORM == "Windows" then
    return '"' .. str .. '"'
  end
  return "'" .. str:gsub("'", "'\\''") .. "'"
end

command.add(nil, {
  ["core:quit"] = function()
    core.quit()
  end,

  ["core:force-quit"] = function()
    core.quit(true)
  end,

  ["core:toggle-fullscreen"] = function()
    fullscreen = not fullscreen
    system.set_window_mode(fullscreen and "fullscreen" or "normal")
  end,

  ["core:reload-module"] = function()
    core.command_view:enter("Reload Module", function(text, item)
      local text = item and item.text or text
      core.reload_module(text)
      core.log("Reloaded module %q", text)
    end, function(text)
      local items = {}
      for name in pairs(package.loaded) do
        table.insert(items, name)
      end
      return common.fuzzy_match(items, text)
    end)
  end,

  ["core:find-command"] = function()
    local commands = command.get_all_valid()
    core.command_view:enter("Do Command", function(text, item)
      if item then
        command.perform(item.command)
      end
    end, function(text)
      local res = common.fuzzy_match(commands, text)
      for i, name in ipairs(res) do
        res[i] = {
          text = command.prettify_name(name),
          info = keymap.get_binding(name),
          command = name,
        }
      end
      return res
    end)
  end,

  ["core:find-file"] = function()
    core.project:index()
    local matcher = FileMatcher(core.project, core.command_view.max_suggestions)
    local shown_version

    core.command_view:enter("Open File From Project", function(text, item)
      active_matcher = nil
      text = item and item.text or text
      core.root_view:open_doc(core.open_doc(text))
    end, function(text)
      active_matcher = matcher
      if matcher.text ~= text or not shown_version then
        matcher:set_text(text)
        if not matcher:run(0.005) then core.wake_thread("find_file") end
      end
      shown_version = matcher.version
      return matcher.results
    end, function()
      active_matcher = nil
    end, function()
      if matcher:is_outdated() then
        if system.get_time() >= matcher.next_pass then
          core.wake_thread("find_file")
        else
          core.request_wakeup(matcher.next_pass)
        end
      end
      return matcher.version ~= shown_version
    end)
  end,

  ["core:rescan-project"] = function()
    core.project:rescan()
  end,

  ["core:new-doc"] = function()
    core.root_view:open_doc(core.open_doc())
  end,

  ["core:open-project"] = function()
    core.command_view:enter("Open Project In New Window", function(text)
      text = common.home_expand(text)
      local info = system.get_file_info(text)
      if not info or info.type ~= "dir" then
        core.error("Not a directory: %s", text)
        return
      end
      -- the new instance detaches itself on POSIX, so no process is left to reap
      system.exec(shell_quote(EXEFILE) .. " " .. shell_quote(system.absolute_path(text)))
    end, dir_suggest)
  end,

  ["core:change-project-folder"] = function()
    core.command_view:enter("Change Project Folder", function(text)
      core.change_project_dir(text == "" and "." or common.home_expand(text))
    end, dir_suggest)
    -- pre-populate with current project directory (CWD)
    local dir = common.home_encode(system.absolute_path("."))
    if dir:sub(-1) ~= PATHSEP then dir = dir .. PATHSEP end
    core.command_view:set_text(dir)
  end,

  ["core:open-file"] = function()
    core.command_view:enter("Open File", function(text)
      core.root_view:open_doc(core.open_doc(common.home_expand(text)))
    end, common.path_suggest)
  end,

  ["core:open-log"] = function()
    local node = core.root_view:get_active_node()
    node:add_view(LogView())
  end,

  ["core:open-user-module"] = function()
    local filename = USERDIR .. "/user/init.lua"
    -- an installed lite starts from the shipped (read-only) default
    if not system.get_file_info(filename) then
      system.mkdir(USERDIR .. "/user")
      local src = assert(io.open(DATADIR .. "/user/init.lua", "rb"))
      local dst = assert(io.open(filename, "wb"))
      dst:write(src:read("*a"))
      src:close()
      dst:close()
    end
    core.root_view:open_doc(core.open_doc(filename))
  end,

  ["core:open-project-module"] = function()
    local filename = ".lite_project.lua"
    if system.get_file_info(filename) then
      core.root_view:open_doc(core.open_doc(filename))
    else
      local doc = core.open_doc()
      core.root_view:open_doc(doc)
      doc:save(filename)
    end
  end,
})


-- only in dev builds
if renderer.dump_glyph_cache then
  command.add(nil, {
    ["core:dump-glyph-cache"] = function()
      local dir = system.absolute_path(".") .. os.date("/glyph-cache-%Y%m%d-%H%M%S")
      local ok, err = system.mkdir(dir)
      if not ok then
        core.error("Cannot create %s: %s", common.home_encode(dir), err)
        return
      end
      renderer.dump_glyph_cache(dir)
      core.request_redraw() -- the dump rides on the next frame
      core.log("Dumping the glyph cache to %s", common.home_encode(dir))
    end,
  })
end
