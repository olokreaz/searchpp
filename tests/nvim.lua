local root, exe, db = arg[1], arg[2], arg[3]
local api = vim.api
vim.opt.runtimepath:prepend(root)
vim.cmd.runtime("plugin/searchpp.lua")
local cfg = { cmd = exe, db = db, root = root }
local spp = require("searchpp")
spp.setup(cfg)
local function await(fn)
  assert(vim.wait(4000, fn, 10), vim.inspect(api.nvim_buf_get_lines(0, 0, 6, false)))
end
local function has(s)
  return table.concat(api.nvim_buf_get_lines(0, 0, -1, false), "\n"):find(s, 1, true) ~= nil
end
local function key(s)
  api.nvim_feedkeys(api.nvim_replace_termcodes(s, true, false, true), "mx", false)
end
local file = root .. "/tests/fixture/b.cpp"
local client = require("searchpp.client")
local done = 0
local function rpc(method, p, check)
  client.request(cfg, method, p, function(r, e)
    check(r, e)
    done = done + 1
  end)
end
rpc("at", { file = file, line = 6, column = 8 }, function(r)
  assert(r.items[1].name == "demo::A::a")
end)
rpc("stats", nil, function(r)
  assert(r.units == 2)
end)
rpc("relations", { symbol = "demo::A::a", query = "Writes dir:in" }, function(r)
  assert(#r.items == 3)
end)
rpc("flow", { symbol = "demo::A::a" }, function(r)
  assert(#r.vertices > 20 and #r.arcs > 20)
end)
rpc("symbols", { query = "kind:field", limit = 1 }, function(r)
  assert(r.truncated and #r.items == 1)
end)
rpc("unknown", nil, function(_, e)
  assert(e:match("Unknown method"))
end)
await(function()
  return done == 6
end)
vim.o.columns = 136
vim.o.lines = 36
vim.cmd.edit(vim.fn.fnameescape(file))
api.nvim_win_set_cursor(0, { 6, 7 })
local origin = api.nvim_get_current_win()
vim.cmd.SearchppFlow()
await(function()
  return has("write obj->a") and has("transform(a)")
end)
assert(vim.bo.filetype == "searchpp")
key("<Tab>")
assert(vim.fn.getline("."):find("int a{};"))
key("j0ww<CR>")
await(function()
  return has("Calls")
end)
key("h")
assert(has("write obj->a"))
local count = api.nvim_buf_line_count(0)
key("j<Space>")
assert(api.nvim_buf_line_count(0) < count)
key("<CR>")
assert(api.nvim_get_current_line():find("◉"))
key("h")
assert(has("demo::A::a"))
key("q")
assert(api.nvim_get_current_win() == origin)
vim.o.columns = 80
vim.cmd.Searchpp()
await(function()
  return has("Writes")
end)
key("<C-q>")
assert(#vim.fn.getqflist() > 0)
vim.cmd.cclose()
vim.cmd("SearchppFind kind:parameter scope:demo::fooAPtr")
await(function()
  return has("param  obj")
end)
key("gd")
assert(api.nvim_buf_get_name(0) == file and api.nvim_win_get_cursor(0)[1] == 5)
vim.cmd.SearchppStop()
assert(#api.nvim_list_wins() == 1)
-- A malformed frame must not poison the next request.
local run = vim
  .system(
    { exe, db, "serve" },
    { text = true, stdin = 'broken\n{"jsonrpc":"2.0","id":"ok","method":"stats"}\n' }
  )
  :wait()
assert(run.code == 0, run.stderr)
local frames = vim.split(run.stdout, "\n")
assert(vim.json.decode(frames[1]).error.code == -32700)
assert(vim.json.decode(frames[2]).id == "ok")
local fresh = vim.fs.dirname(db) .. "/editor.db"
for _, suffix in ipairs({ "", "-wal", "-shm" }) do
  vim.fn.delete(fresh .. suffix)
end
local messages = {}
vim.notify = function(msg)
  messages[#messages + 1] = msg
end
spp.setup({
  cmd = exe,
  db = fresh,
  compile_commands = vim.fs.dirname(db) .. "/compile_commands.json",
})
vim.cmd.SearchppIndex()
await(function()
  return #messages >= 2
end)
assert(messages[2]:find("failed 0"), messages[2])
vim.cmd.SearchppStats()
await(function()
  return #messages >= 3
end)
assert(messages[3]:find("2 TU"), messages[3])
vim.cmd.SearchppStop()
local old = vim.fs.dirname(db) .. "/old #?%.db"
local switched
client.request(
  { cmd = exe, db = old },
  "relations",
  { symbol = "demo::A::a", query = "Writes dir:in" },
  function(r, e)
    assert(not e, e)
    switched = #r.items
  end
)
await(function()
  return switched == 3
end)
spp.stop()
local missing = vim.fs.dirname(db) .. "/absent-index.db"
local no_index = vim.system({ exe, missing, "serve" }, { text = true, stdin = "" }):wait()
assert(no_index.code ~= 0 and not vim.uv.fs_stat(missing))
