local client = require("searchpp.client")
local ui = require("searchpp.ui")
local M = {}
local root = vim.fn.fnamemodify(debug.getinfo(1, "S").source:sub(2), ":p:h:h:h")
local config = {}
local indexing
function M.stop()
  ui.close()
  client.stop()
end
function M.setup(opts)
  M.stop()
  config = opts or {}
end
local function settings()
  local file = vim.api.nvim_buf_get_name(0)
  local dir = config.root
    or vim.fs.root(file ~= "" and file or vim.fn.getcwd(), { "project.sqlite" })
    or vim.fs.root(file ~= "" and file or vim.fn.getcwd(), { ".git" })
    or vim.fn.getcwd()
  local function path(s)
    s = vim.fn.expand(s)
    return vim.fs.normalize(s:sub(1, 1) == "/" and s or vim.fs.joinpath(dir, s))
  end
  if config.root then
    dir = vim.fn.fnamemodify(vim.fn.expand(dir), ":p")
  end
  local exe = root .. "/build/semgraph"
  return {
    cmd = config.cmd or (vim.fn.executable(exe) == 1 and exe or "semgraph"),
    db = path(config.db or "project.sqlite"),
    compile = path(config.compile_commands or "build/compile_commands.json"),
    jobs = config.jobs or 2,
  }
end
function M.find(query)
  ui.open(settings(), "symbols", { query = query or "" })
end
local function at(mode, name)
  local cfg = settings()
  if name and name ~= "" then
    ui.open(cfg, mode, { symbol = name })
    return
  end
  local file = vim.uv.fs_realpath(vim.api.nvim_buf_get_name(0))
  if not file then
    vim.notify("Searchpp needs a saved source file", vim.log.levels.WARN)
    return
  end
  if vim.bo.modified then
    vim.notify(
      "Searchpp uses indexed positions. Unsaved changes may shift them.",
      vim.log.levels.WARN
    )
  end
  ui.open(cfg, "at", require("searchpp.position")(file), mode)
end
function M.inspect(name)
  at("relations", name)
end
function M.flow(name)
  at("flow", name)
end
function M.stats()
  client.request(settings(), "stats", nil, function(r, err)
    vim.notify(
      err or ("Searchpp · %d TU · %d symbols · %d edges"):format(r.units, r.symbols, r.edges),
      err and vim.log.levels.ERROR or vim.log.levels.INFO
    )
  end)
end
function M.index()
  if indexing then
    vim.notify("Searchpp index already running")
    return
  end
  local cfg = settings()
  if vim.fn.filereadable(cfg.compile) == 0 then
    vim.notify("Missing " .. cfg.compile, vim.log.levels.ERROR)
    return
  end
  local err = ""
  local ok, job = pcall(
    vim.system,
    { cfg.cmd, cfg.db, "index", cfg.compile, tostring(cfg.jobs) },
    {
      text = true,
      stderr = function(_, chunk)
        if chunk then
          err = (err .. chunk):sub(-2048)
        end
      end,
    },
    vim.schedule_wrap(function(result)
      indexing = nil
      vim.notify(
        "Searchpp · " .. (result.stdout or "") .. (result.code ~= 0 and err or ""),
        result.code == 0 and vim.log.levels.INFO or vim.log.levels.ERROR
      )
      ui.refresh(cfg.db)
    end)
  )
  if not ok then
    vim.notify(tostring(job), vim.log.levels.ERROR)
    return
  end
  indexing = job
  vim.notify("Searchpp · indexing " .. cfg.db)
end
return M
