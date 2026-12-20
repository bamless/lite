require "core.strict"
local common = require "core.common"
local config = require "core.config"
local style = require "core.style"
local command
local keymap
local RootView
local StatusView
local CommandView
local Doc

local core = {}
local redraw_requested = true
local next_wakeup = math.huge
local detected_fps = config.fps
local scale_override = tonumber(os.getenv("LITE_SCALE"))

local function update_refresh_rate()
  local fps = system.get_refresh_rate()
  if not fps or fps == config.fps or config.fps ~= detected_fps then return end
  core.log_quiet("Display refresh rate is %d Hz", fps)
  config.fps, detected_fps = fps, fps
end

local function get_scale()
  local scale = scale_override or system.get_display_scale()
  return scale and scale * config.scale
end

local function update_scale()
  local scale = get_scale()
  if not scale or scale == style.scale then return end

  local old = style.scale
  style.set_scale(scale)
  -- the first call runs before there is anything to tell or to log
  if not old then return end

  for _, view in ipairs(core.root_view.root_node:get_children()) do
    view:on_scale_change(scale, old)
  end

  core.log_quiet("Scale is now %g", scale)
  core.request_redraw()
end

update_scale()


local rescan_requested = false

local function project_scan_thread()
  local function diff_files(a, b)
    if #a ~= #b then return true end
    for i, v in ipairs(a) do
      if b[i].filename ~= v.filename
      or b[i].modified ~= v.modified then
        return true
      end
    end
  end

  local function compare_file(a, b)
    return a.filename < b.filename
  end

  local function get_files(path, t)
    coroutine.yield()
    t = t or {}
    local size_limit = config.file_size_limit * 10e5
    local all = system.list_dir(path) or {}
    local dirs, files = {}, {}

    for _, file in ipairs(all) do
      if not common.match_pattern(file, config.ignore_files) then
        local file = (path ~= "." and path .. PATHSEP or "") .. file
        local info = system.get_file_info(file)
        if info and info.size < size_limit then
          info.filename = file
          table.insert(info.type == "dir" and dirs or files, info)
        end
      end
    end

    table.sort(dirs, compare_file)
    for _, f in ipairs(dirs) do
      table.insert(t, f)
      get_files(f.filename, t)
    end

    table.sort(files, compare_file)
    for _, f in ipairs(files) do
      table.insert(t, f)
    end

    return t
  end

  while true do
    -- get project files and replace previous table if the new table is
    -- different
    rescan_requested = false
    local t = get_files(".")

    -- a rescan requested mid-scan (e.g. the project dir changed) makes this
    -- result stale, so drop it and start over
    if not rescan_requested and diff_files(core.project_files, t) then
      core.project_files = t
      core.request_redraw()
    end

    -- wait for next scan, unless someone asked for one during this scan
    if not rescan_requested then
      coroutine.yield(config.project_scan_rate)
    end
  end
end


function core.rescan_project()
  rescan_requested = true
  local thread = core.threads["project_scan"]
  if thread then thread.wake = 0 end
  core.request_redraw()
end


function core.change_project_dir(path)
  local info = system.get_file_info(path)
  if not info or info.type ~= "dir" then
    core.error("Not a directory: %s", path)
    return false
  end

  for _, doc in ipairs(core.docs) do
    if doc.filename then
      doc.filename = system.absolute_path(doc.filename)
    end
  end

  system.chdir(path)
  core.project_files = {}
  core.rescan_project()
  core.log("Changed project directory to %s",
    common.home_encode(system.absolute_path(".")))

  if not core.load_project_module() then
    command.perform("core:open-log")
  end
  return true
end


function core.init()
  command = require "core.command"
  keymap = require "core.keymap"
  RootView = require "core.rootview"
  StatusView = require "core.statusview"
  CommandView = require "core.commandview"
  Doc = require "core.doc"

  local project_dir = PORTABLE and EXEDIR or "."
  local files = {}
  for i = 2, #ARGS do
    local info = system.get_file_info(ARGS[i]) or {}
    if info.type == "file" then
      table.insert(files, system.absolute_path(ARGS[i]))
    elseif info.type == "dir" then
      project_dir = ARGS[i]
    end
  end

  -- if opening with a file, set the project to its parent directory
  if #ARGS == 2 and #files == 1 then
    project_dir = files[1]:match("^(.*[/\\])") or project_dir
  end

  system.chdir(project_dir)

  core.frame_start = 0
  core.frame_dt = 1 / config.fps
  core.clip_rect_stack = {{ 0,0,0,0 }}
  core.log_items = {}
  core.docs = {}
  core.threads = setmetatable({}, { __mode = "k" })
  core.project_files = {}

  core.root_view = RootView()
  core.command_view = CommandView()
  core.status_view = StatusView()

  core.root_view.root_node:split("down", core.command_view, true)
  core.root_view.root_node.b:split("down", core.status_view, true)

  core.add_thread(project_scan_thread, "project_scan")
  command.add_defaults()
  local got_plugin_error = not core.load_plugins()
  local got_user_error = not core.try(require, "user")
  local got_project_error = not core.load_project_module()

  -- the user module may have changed `config.scale` or the font sizes
  style.set_scale(get_scale() or style.scale)

  for _, filename in ipairs(files) do
    core.root_view:open_doc(core.open_doc(filename))
  end

  if got_plugin_error or got_user_error or got_project_error then
    command.perform("core:open-log")
  end
end


local state_dir = PORTABLE and EXEDIR or USERDIR
local temp_uid = (system.get_time() * 1000) % 0xffffffff
local temp_file_prefix = string.format(".lite_temp_%08x", temp_uid)
local temp_file_counter = 0

local function delete_temp_files()
  for _, filename in ipairs(system.list_dir(state_dir)) do
    if filename:find(temp_file_prefix, 1, true) == 1 then
      os.remove(state_dir .. PATHSEP .. filename)
    end
  end
end


function core.temp_filename(ext)
  temp_file_counter = temp_file_counter + 1
  return state_dir .. PATHSEP .. temp_file_prefix
      .. string.format("%06x", temp_file_counter) .. (ext or "")
end


function core.quit(force)
  if force then
    delete_temp_files()
    os.exit()
  end
  local dirty_count = 0
  local dirty_name
  for _, doc in ipairs(core.docs) do
    if doc:is_dirty() then
      dirty_count = dirty_count + 1
      dirty_name = doc:get_name()
    end
  end
  if dirty_count > 0 then
    local text
    if dirty_count == 1 then
      text = string.format("\"%s\" has unsaved changes. Quit anyway?", dirty_name)
    else
      text = string.format("%d docs have unsaved changes. Quit anyway?", dirty_count)
    end
    local confirm = system.show_confirm_dialog("Unsaved Changes", text)
    if not confirm then return end
  end
  core.quit(true)
end


function core.load_plugins()
  local modnames, seen = {}, {}
  for _, dir in ipairs({ DATADIR, USERDIR }) do
    for _, filename in ipairs(system.list_dir(dir .. "/plugins") or {}) do
      local modname = "plugins." .. filename:gsub(".lua$", "")
      if not seen[modname] then
        seen[modname] = true
        table.insert(modnames, modname)
      end
    end
  end

  local no_errors = true
  for _, modname in ipairs(modnames) do
    local ok = core.try(require, modname)
    if ok then
      core.log_quiet("Loaded plugin %q", modname)
    else
      no_errors = false
    end
  end
  return no_errors
end


function core.load_project_module()
  local filename = ".lite_project.lua"
  if system.get_file_info(filename) then
    return core.try(function()
      local fn, err = loadfile(filename)
      if not fn then error("Error when loading project module:\n\t" .. err) end
      fn()
      core.log_quiet("Loaded project module")
    end)
  end
  return true
end


function core.reload_module(name)
  local old = package.loaded[name]
  package.loaded[name] = nil
  local new = require(name)
  if type(old) == "table" then
    for k, v in pairs(new) do old[k] = v end
    package.loaded[name] = old
  end
end


function core.set_active_view(view)
  assert(view, "Tried to set active view to nil")
  if view ~= core.active_view then
    core.last_active_view = core.active_view
    core.active_view = view
  end
end


function core.add_thread(f, weak_ref)
  local key = weak_ref or #core.threads + 1
  local fn = function() return core.try(f) end
  core.threads[key] = { cr = coroutine.create(fn), wake = 0 }
end

-- The currently running thread, if any
local current_thread = nil

-- Besides `coroutine.yield()` (run again next pass) and
-- `coroutine.yield(seconds)` (run again after a delay), a thread has two ways
-- to wait for work without keeping an idle main loop awake:
--
-- * `coroutine.yield(core.WHEN_AWAKE)`: resumed on every pass the main loop
--   makes anyway, but never a reason to make one. Suits a thread that polls
--   for work which is always produced during a pass, like the highlighter
--   (work comes from edits and drawing). Anything that changes state outside
--   a pass must still wake the loop, with `core.request_redraw()`.
--
-- * `coroutine.yield(math.huge)`: parked. It isn't resumed at all until
--   someone calls `core.wake_thread` with the key the thread was added under.
--   Suits a thread whose work is announced explicitly.
core.WHEN_AWAKE = {}

-- Returns the currently running thread, if any
function core.current_thread()
  local thread = current_thread
  if thread and coroutine.running() == thread.cr then
    return thread
  else
    return nil
  end
end


-- Wakes a parked thread via its handle.
function core.wake(thread_handle)
  if thread_handle.wake == math.huge then
    thread_handle.wake = 0
  end
end


-- Wakes a parked thread. Pass the key the thread was added under: a numeric
-- key is not stable, as it shifts when earlier threads finish. Threads in a
-- timed wait are left alone, so repeated wakes can't cut short a deliberate
-- delay such as a debounce.
function core.wake_thread(key)
  local thread = core.threads[key]
  if thread then
    core.wake(thread)
  end
end


-- Views call this from `update()` to be updated again at `time` (as returned
-- by `system.get_time()`) even if no event arrives, e.g. for the next caret
-- blink. `core.step` clears the request, so views ask again on every update.
-- Threads should `coroutine.yield(seconds)` instead.
function core.request_wakeup(time)
  next_wakeup = math.min(next_wakeup, time)
end


-- Asks for a frame to be drawn on the next pass of the main loop. Anything
-- that changes what's on screen must call this, including threads: an idle
-- main loop only wakes for events, wake-up requests and redraw requests.
function core.request_redraw()
  redraw_requested = true
end


function core.push_clip_rect(x, y, w, h)
  local x2, y2, w2, h2 = table.unpack(core.clip_rect_stack[#core.clip_rect_stack])
  local r, b, r2, b2 = x+w, y+h, x2+w2, y2+h2
  x, y = math.max(x, x2), math.max(y, y2)
  b, r = math.min(b, b2), math.min(r, r2)
  w, h = r-x, b-y
  table.insert(core.clip_rect_stack, { x, y, w, h })
  renderer.set_clip_rect(x, y, w, h)
end


function core.pop_clip_rect()
  table.remove(core.clip_rect_stack)
  local x, y, w, h = table.unpack(core.clip_rect_stack[#core.clip_rect_stack])
  renderer.set_clip_rect(x, y, w, h)
end


function core.open_doc(filename)
  if filename then
    -- try to find existing doc for filename
    local abs_filename = system.absolute_path(filename)
    for _, doc in ipairs(core.docs) do
      if doc.filename
      and abs_filename == system.absolute_path(doc.filename) then
        return doc
      end
    end
  end
  -- no existing doc for filename; create new
  local doc = Doc(filename)
  table.insert(core.docs, doc)
  core.log_quiet(filename and "Opened doc \"%s\"" or "Opened new doc",
    filename and common.home_encode(filename))
  return doc
end


function core.get_views_referencing_doc(doc)
  local res = {}
  local views = core.root_view.root_node:get_children()
  for _, view in ipairs(views) do
    if view.doc == doc then table.insert(res, view) end
  end
  return res
end


local function log(icon, icon_color, fmt, ...)
  local text = string.format(fmt, ...)
  if icon then
    core.status_view:show_message(icon, icon_color, text)
  end

  core.request_redraw()

  local info = debug.getinfo(2, "Sl")
  local at = string.format("%s:%d", info.short_src, info.currentline)
  local item = { text = text, time = os.time(), at = at }
  table.insert(core.log_items, item)
  if #core.log_items > config.max_log_items then
    table.remove(core.log_items, 1)
  end
  return item
end


function core.log(...)
  return log("i", style.text, ...)
end


function core.log_quiet(...)
  return log(nil, nil, ...)
end


function core.error(...)
  return log("!", style.accent, ...)
end


function core.try(fn, ...)
  local err
  local ok, res = xpcall(fn, function(msg)
    local item = core.error("%s", msg)
    item.info = debug.traceback(nil, 2):gsub("\t", "")
    err = msg
  end, ...)
  if ok then
    return true, res
  end
  return false, err
end


function core.on_event(type, ...)
  local did_keymap = false
  if type == "textinput" then
    core.root_view:on_text_input(...)
  elseif type == "keypressed" then
    did_keymap = core.root_view:on_key_pressed(...)
      or keymap.on_key_pressed(...)
  elseif type == "keyreleased" then
    keymap.on_key_released(...)
  elseif type == "mousemoved" then
    core.root_view:on_mouse_moved(...)
  elseif type == "mousepressed" then
    core.root_view:on_mouse_pressed(...)
  elseif type == "mousereleased" then
    core.root_view:on_mouse_released(...)
  elseif type == "mousewheel" then
    local y, x = ...
    -- shift+wheel scrolls sideways, for mice and systems that don't send
    -- horizontal wheel events of their own. Scrolling down goes right.
    if x == 0 and keymap.modkeys["shift"] then
      y, x = 0, -y
    end
    core.root_view:on_mouse_wheel(y, x)
  elseif type == "filedropped" then
    local filename, mx, my = ...
    local info = system.get_file_info(filename)
    if info and info.type == "dir" then
      system.exec(string.format("%q %q", EXEFILE, filename))
    else
      local ok, doc = core.try(core.open_doc, filename)
      if ok then
        local node = core.root_view.root_node:get_child_overlapping_point(mx, my)
        node:set_active_view(node.active_view)
        core.root_view:open_doc(doc)
      end
    end
  elseif type == "displaychanged" then
    update_refresh_rate()
  elseif type == "quit" then
    core.quit()
  end
  return did_keymap
end


function core.step()
  -- handle events
  local did_keymap = false
  local mouse_moved = false
  local mouse = { x = 0, y = 0, dx = 0, dy = 0 }

  for type, a,b,c,d in system.poll_event do
    if type == "net" then
      local net = package.loaded["core.net"]
      if net then
        core.try(net.on_event, a)
      else
        core.error("Net event for client %d, but core.net is not loaded", a)
      end
      goto continue
    end

    if type == "mousemoved" then
      mouse_moved = true
      mouse.x, mouse.y = a, b
      mouse.dx, mouse.dy = mouse.dx + c, mouse.dy + d
    elseif type == "textinput" and did_keymap then
      did_keymap = false
    else
      local _, res = core.try(core.on_event, type, a, b, c, d)
      did_keymap = res or did_keymap
    end

    core.request_redraw()

    ::continue::
  end

  if mouse_moved then
    core.try(core.on_event, "mousemoved", mouse.x, mouse.y, mouse.dx, mouse.dy)
  end

  -- update
  local width, height = renderer.get_size()
  update_scale()

  -- views re-request their wake-ups here, so drop the previous ones
  next_wakeup = math.huge
  core.root_view.size.x, core.root_view.size.y = width, height
  core.root_view:update()

  if not redraw_requested then return false end
  redraw_requested = false

  -- close unreferenced docs
  for i = #core.docs, 1, -1 do
    local doc = core.docs[i]
    if #core.get_views_referencing_doc(doc) == 0 then
      table.remove(core.docs, i)
      core.log_quiet("Closed doc \"%s\"", doc:get_name())
    end
  end

  -- update window title
  local name = core.active_view:get_name()
  local title = (name ~= "---") and (name .. " - lite") or  "lite"
  if title ~= core.window_title then
    system.set_window_title(title)
    core.window_title = title
  end

  -- draw
  renderer.begin_frame()
  core.clip_rect_stack[1] = { 0, 0, width, height }
  renderer.set_clip_rect(table.unpack(core.clip_rect_stack[1]))
  core.root_view:draw()
  renderer.end_frame(config.fps)
  return true
end


local threads_start = 0

local run_threads = coroutine.wrap(function()
  while true do
    local max_time = 1 / config.fps - 0.004
    local ran_any_threads = false

    for k, thread in pairs(core.threads) do
      -- run thread
      if thread.wake < system.get_time() then

        current_thread = thread
        local _, wait = assert(coroutine.resume(thread.cr))
        current_thread = nil

        thread.when_awake = (wait == core.WHEN_AWAKE)
        if coroutine.status(thread.cr) == "dead" then
          if type(k) == "number" then
            table.remove(core.threads, k)
          else
            core.threads[k] = nil
          end
        elseif thread.when_awake then
          thread.wake = 0
        elseif wait then
          thread.wake = system.get_time() + wait
        end
        if not thread.when_awake then
          ran_any_threads = true
        end
      end

      -- stop running threads if we're about to hit the end of frame
      if system.get_time() - threads_start > max_time then
        coroutine.yield()
      end
    end

    if not ran_any_threads then
      coroutine.yield()
    end
  end
end)


function core.run()
  local idled = true
  local next_frame = 0
  while true do
    local now = system.get_time()
    if idled then
      core.frame_dt = 1 / config.fps
    else
      core.frame_dt = math.min(now - core.frame_start, 0.1)
    end
    core.frame_start = now
    idled = false

    local did_redraw = core.step()
    threads_start = system.get_time()
    run_threads()

    -- When nothing changed, block until the next event or the earliest
    -- deadline instead of running every frame. We must not wait if:
    -- * this pass drew: `core.step` clears the redraw request before drawing,
    --   and an animation (`View:move_towards`) only asks for its next frame
    --   in the next update;
    -- * a thread requested a redraw (e.g. the highlighter finished a batch).
    --
    -- A thread that yielded without a delay keeps a `wake` in the past, as do
    -- threads skipped once `run_threads` ran out of time, so busy threads
    -- still run every frame.
    if not did_redraw and not redraw_requested then
      local deadline = next_wakeup
      for _, thread in pairs(core.threads) do
        if not thread.when_awake then
          deadline = math.min(deadline, thread.wake)
        end
      end
      local timeout = deadline - system.get_time()
      if timeout > 0 then
        system.wait_event(timeout)
        idled = true
      end
    end

    local frame = 1 / config.fps
    next_frame = next_frame + frame
    if next_frame < core.frame_start then
      next_frame = core.frame_start + frame
    end

    if not did_redraw then
      system.sleep(next_frame - system.get_time())
    end
  end
end


function core.on_error(err)
  -- write error to file
  local fp, ferr = io.open(state_dir .. "/error.txt", "wb")
  assert(fp, "Could not open error log file: " .. ferr)
  fp:write("Error: " .. tostring(err) .. "\n")
  fp:write(debug.traceback(nil, 4))
  fp:close()
  -- save copy of all unsaved documents
  for _, doc in ipairs(core.docs) do
    if doc:is_dirty() and doc.filename then
      doc:save(doc.filename .. "~")
    end
  end
end


return core
