local core = require "core"
local Object = require "core.object"


-- Fuzzy matches the files of a project in small steps
local FileMatcher = Object:extend()


function FileMatcher:new(project, limit)
  self.project = project
  self.limit = limit
  self.version = 0
  self:set_text("")
end


function FileMatcher:set_text(text)
  self.text = text
  self.next_dir = nil
  self.files = nil
  self.pass_version = nil
  self.next_pass = 0
  self.results = {}
  self:start_over()
  self.version = self.version + 1
end


function FileMatcher:start_over()
  self.best = {}
  self.matched = {}
  self.project_reloads = self.project.reloads
end


function FileMatcher:is_outdated()
  return self.pass_version ~= self.project.version
end


local function start_pass(self)
  -- some matches may be gone, but show them until this pass is done
  self.keep_results = self.project_reloads ~= self.project.reloads
  if self.keep_results then self:start_over() end
  self.pass_version = self.project.version
  self.pass_start = system.get_time()
  self.next_dir = self.project:each_loaded_dir()
end


local function is_better(a, b)
  return a.score > b.score or a.score == b.score and a.filename < b.filename
end


local function add_match(self, filename, score)
  local best, limit = self.best, self.limit
  local worst = best[limit]
  if worst and score < worst.score then return end
  local match = { filename = filename, score = score }
  if worst and not is_better(match, worst) then return end

  local i = math.min(#best + 1, limit)
  while i > 1 and is_better(match, best[i - 1]) do
    best[i] = best[i - 1]
    i = i - 1
  end
  best[i] = match
  self.changed = true
end


local function match_some_files(self)
  local files, first = self.files, self.next_file
  local last = math.min(first + 63, #files)
  for i = first, last do
    local score = system.fuzzy_match(files[i], self.text)
    if score then add_match(self, files[i], score) end
  end
  self.next_file = last + 1
  if last == #files then self.files = nil end
end


local function publish(self)
  if not self.changed then return end
  self.changed = false
  self.results = {}
  for i, match in ipairs(self.best) do self.results[i] = match.filename end
  self.version = self.version + 1
  core.request_redraw()
end


-- Matches for about that long. Returns true once it has gone through all files
-- loaded so far.
function FileMatcher:run(seconds)
  local deadline = system.get_time() + seconds
  if not self.next_dir then
    if not self:is_outdated() then return true end
    start_pass(self)
  end

  repeat
    if self.files then
      match_some_files(self)
    else
      local dir = self.next_dir()
      if not dir then
        self.next_dir = nil
        -- leave most of the time to indexing
        local now = system.get_time()
        self.next_pass = now + math.max(0.1, (now - self.pass_start) * 2)
        self.changed = self.changed or self.keep_results
        publish(self)
        return true
      end
      if self.matched[dir] ~= dir.files then
        self.matched[dir] = dir.files
        self.files, self.next_file = dir.files, 1
      end
    end
  until system.get_time() > deadline

  if not self.keep_results then publish(self) end
  return false
end


return FileMatcher
