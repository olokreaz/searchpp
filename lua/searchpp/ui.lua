local api = vim.api
local client = require("searchpp.client")
local M = {}
local ns = api.nvim_create_namespace("searchpp")
local active
local load, draw
local function clean(t)
  return (t or ""):gsub("[%c]", " ")
end
local function note(message)
  vim.notify("Searchpp · " .. message, vim.log.levels.WARN)
end
local function paint()
  for name, h in pairs({
    Accent = { fg = "#cba6f7", bold = true },
    In = { fg = "#89b4fa" },
    Out = { fg = "#94e2d5" },
    Maybe = { fg = "#f9e2af" },
    Dim = { fg = "#9399b2" },
    Match = { bg = "#f9e2af", fg = "#181825", bold = true },
    Surface = { bg = "#1e1e2e", fg = "#cdd6f4" },
    Line = { bg = "#313244" },
    Border = { fg = "#6c7086", bg = "#1e1e2e" },
  }) do
    h.default = true
    api.nvim_set_hl(0, "Searchpp" .. name, h)
  end
end
local function config(preview)
  local width = vim.o.columns - 6
  local height = vim.o.lines - vim.o.cmdheight - 6
  local side = width >= 97
  local left = math.floor(width * 0.49)
  local top = math.floor(height * 0.51)
  return {
    relative = "editor",
    style = "minimal",
    border = "rounded",
    zindex = 60,
    row = preview and not side and top + 4 or 1,
    col = preview and side and left + 4 or 1,
    width = side and (preview and width - left or left) or width + 2,
    height = side and height or (preview and height - top - 1 or top),
    focusable = not preview,
  }
end
local function buffer()
  local b = api.nvim_create_buf(false, true)
  vim.bo[b].bufhidden = "wipe"
  vim.bo[b].swapfile = false
  vim.bo[b].modifiable = false
  return b
end
local function replace(b, lines)
  vim.bo[b].modifiable = true
  api.nvim_buf_set_lines(b, 0, -1, false, lines)
  vim.bo[b].modifiable = false
end
local function window(b, preview)
  local win = api.nvim_open_win(b, not preview, config(preview))
  local wo = vim.wo[win]
  wo.wrap = false
  wo.cursorline = true
  wo.scrolloff = 2
  wo.sidescrolloff = 5
  wo.winhighlight =
    "Normal:SearchppSurface,NormalFloat:SearchppSurface,FloatBorder:SearchppBorder,CursorLine:SearchppLine,CursorLineNr:SearchppAccent,LineNr:SearchppDim"
  if preview then
    wo.number = true
    wo.numberwidth = 4
  end
  return win
end
local function title(win, t, foot)
  api.nvim_win_set_config(win, {
    title = { { " " .. clean(t) .. " ", "SearchppAccent" } },
    footer = {
      { " " .. clean(foot) .. " ", "SearchppDim" },
    },
  })
end
function M.close()
  local s = active
  if not s then
    return
  end
  active = nil
  api.nvim_del_augroup_by_id(s.group)
  for _, w in ipairs({ s.code, s.win, s.prompt }) do
    if api.nvim_win_is_valid(w) then
      api.nvim_win_close(w, true)
    end
  end
end
local function current(s)
  return s.rows[api.nvim_win_get_cursor(s.win)[1]]
end
local function preview(s)
  local row = current(s)
  local pos = row and row.pos
  local b = s.preview
  api.nvim_buf_clear_namespace(b, ns, 0, -1)
  if not pos or pos.file == "" then
    replace(b, { "", "  No source location" })
    s.file = nil
    title(s.code, "Source", "")
    return
  end
  if s.file ~= pos.file then
    local lines
    for _, buf in ipairs(api.nvim_list_bufs()) do
      if api.nvim_buf_is_loaded(buf) and api.nvim_buf_get_name(buf) == pos.file then
        lines = api.nvim_buf_get_lines(buf, 0, -1, false)
        break
      end
    end
    if not lines and vim.fn.filereadable(pos.file) == 1 then
      local ok, data = pcall(vim.fn.readfile, pos.file)
      if ok then
        lines = data
      end
    end
    replace(b, lines or { "  Source unavailable" })
    s.file = pos.file
  end
  local ln = math.max(1, math.min(pos.line, api.nvim_buf_line_count(b)))
  local text = api.nvim_buf_get_lines(b, ln - 1, ln, false)[1] or ""
  local col = math.min(math.max(0, pos.column - 1), #text)
  if col < #text then
    local token = text:sub(col + 1):match("^[%w_]+") or vim.fn.strcharpart(text:sub(col + 1), 0, 1)
    api.nvim_buf_set_extmark(
      b,
      ns,
      ln - 1,
      col,
      { end_col = col + #token, hl_group = "SearchppMatch", priority = 200 }
    )
  end
  api.nvim_win_set_cursor(s.code, { ln, col })
  api.nvim_win_call(s.code, function()
    vim.cmd("normal! zz")
  end)
  local desc = row.target.type
  if row.edge then
    local e = row.edge
    desc = (e.potential and "potential" or "exact") .. " · " .. (e.contextName or desc)
    if type(e.arguments) == "table" and e.arguments.operation then
      desc = desc .. " · " .. e.arguments.operation
    end
  end
  local frames = row.target.frames
  if frames and #frames > 0 then
    desc = frames[#frames]
  end
  title(s.code, vim.fs.basename(pos.file) .. ":" .. pos.line .. ":" .. pos.column, desc)
end
local flow_rows = require("searchpp.graph")
draw = function(s, page)
  s.page = page
  local result = page.result
  local mode = page.mode
  local rows, center = {}, 1
  local headline
  if mode == "flow" then
    rows, center = flow_rows(page)
    headline = "Flow · "
      .. #result.vertices
      .. " nodes · "
      .. #result.arcs
      .. " edges · "
      .. (page.params.direction or "both")
      .. " · "
      .. (page.params.depth or 10)
  elseif mode == "relations" then
    headline = result.anchor.name
      .. " · "
      .. (page.params.query ~= "" and page.params.query or "Relations")
    for _, e in ipairs(result.items) do
      local incoming = e.direction == "in"
      local v = e.target
      if v then
        local arrow = incoming and "← " or "→ "
        local label = " " .. arrow .. (e.potential and "~" or "") .. e.kind .. "  " .. v.name
        if e.kind == "Calls" and type(e.arguments) == "table" then
          local args = {}
          for _, a in ipairs(e.arguments) do
            args[#args + 1] = a.text or "?"
          end
          label = label .. " (" .. table.concat(args, ", ") .. ")"
        end
        table.insert(rows, {
          pos = e,
          target = v,
          edge = e,
          label = label,
          hl = e.potential and "Maybe" or incoming and "In" or "Out",
          detail = vim.fs.basename(e.file) .. ":" .. e.line,
        })
      end
    end
  else
    headline = mode == "at" and "At cursor" or "Symbols · " .. (page.params.query or "")
    for _, v in ipairs(result.items) do
      table.insert(rows, {
        pos = v,
        target = v,
        label = " " .. v.kind .. "  " .. (v.kind == "file" and vim.fs.basename(v.name) or v.name),
        detail = v.type,
        hl = v.kind == "field" and "Out" or "In",
      })
    end
  end
  s.rows = rows
  local lines = {}
  for _, r in ipairs(rows) do
    lines[#lines + 1] = clean(r.label)
  end
  if #lines == 0 then
    lines = { "  No matches   / filter   f find symbols" }
  end
  replace(s.buf, lines)
  api.nvim_buf_clear_namespace(s.buf, ns, 0, -1)
  for i, r in ipairs(rows) do
    api.nvim_buf_set_extmark(s.buf, ns, i - 1, 0, {
      end_col = #lines[i],
      hl_group = "Searchpp" .. r.hl,
      virt_text = { { "  " .. clean(r.detail), "SearchppDim" } },
      virt_text_pos = "eol",
    })
  end
  local index = math.min(page.index or center, #lines)
  api.nvim_win_set_cursor(s.win, { index, 0 })
  local foot = mode == "flow" and "↵ focus  Space fold  Tab code  0 root  ?"
    or "/ filter  ↵ explore  v flow  Tab code  ?"
  title(s.win, "Searchpp · " .. headline .. (result.truncated and " · LIMIT (L)" or ""), foot)
  preview(s)
end
local function push(s)
  if not s.page then
    return
  end
  s.page.index = api.nvim_win_get_cursor(s.win)[1]
  table.insert(s.history, s.page)
  if #s.history > 32 then
    table.remove(s.history, 1)
  end
end
load = function(s, mode, params, remember, after)
  s.seq = s.seq + 1
  local seq = s.seq
  title(s.win, "Searchpp · loading " .. mode, "q close")
  client.request(s.cfg, mode, params, function(result, err)
    if active ~= s or s.seq ~= seq or not api.nvim_win_is_valid(s.win) then
      return
    end
    if err then
      if s.page then
        draw(s, s.page)
      else
        M.close()
      end
      note(err)
      return
    end
    if mode == "at" and #result.items == 1 then
      load(s, after, { symbol = result.items[1].id }, remember)
      return
    end
    if remember then
      push(s)
    end
    draw(s, { mode = mode, params = params, result = result, after = after })
  end)
end
function M.refresh(db)
  local s = active
  if s and s.cfg.db == db and s.page and not s.prompt then
    s.file = nil
    s.history = {}
    load(s, s.page.mode, s.page.params, false, s.page.after)
  end
end
local function jump(s, pos)
  if not pos or vim.fn.filereadable(pos.file) == 0 then
    note("Source file unavailable")
    return
  end
  M.close()
  if not api.nvim_win_is_valid(s.origin) then
    return
  end
  api.nvim_set_current_win(s.origin)
  vim.cmd("normal! m'")
  local b = vim.fn.bufadd(pos.file)
  vim.fn.bufload(b)
  api.nvim_win_set_buf(s.origin, b)
  api.nvim_win_set_cursor(
    s.origin,
    { math.max(1, math.min(pos.line, api.nvim_buf_line_count(b))), math.max(0, pos.column - 1) }
  )
  vim.cmd("normal! zvzz")
end
-- Keep live results out of navigation history until the user accepts the filter.
local function search(s, symbols)
  local old = s.page
  local mode = symbols and "symbols" or "relations"
  local original = api.nvim_win_get_cursor(s.win)[1]
  local b = buffer()
  local cfg = config(false)
  cfg.height = 1
  cfg.row = cfg.row + config(false).height - 1
  cfg.zindex = 65
  local initial = old.mode == mode and old.params.query or ""
  vim.bo[b].modifiable = true
  api.nvim_buf_set_lines(b, 0, -1, false, { initial })
  local w = api.nvim_open_win(b, true, cfg)
  s.prompt = w
  api.nvim_win_set_cursor(w, { 1, #initial })
  local function hint(status)
    title(w, "/ " .. mode .. "  " .. status, "Enter apply   Esc cancel   Ctrl-N/P")
  end
  hint("")
  local saved, raw
  local function finish(accept)
    if s.prompt ~= w then
      return
    end
    local q = api.nvim_get_current_line()
    s.prompt = nil
    s.seq = s.seq + 1
    vim.cmd("stopinsert")
    api.nvim_win_close(w, true)
    api.nvim_set_current_win(s.win)
    old.index = original
    s.page = old
    if not accept then
      draw(s, old)
      return
    end
    if saved and raw == q then
      table.insert(s.history, old)
      if #s.history > 32 then
        table.remove(s.history, 1)
      end
      draw(s, saved)
    else
      draw(s, old)
      load(s, mode, { query = q, symbol = not symbols and old.result.anchor.id or nil }, true)
    end
  end
  local function update()
    if active ~= s or s.prompt ~= w then
      return
    end
    local q = api.nvim_buf_get_lines(b, 0, 1, false)[1] or ""
    s.seq = s.seq + 1
    local seq = s.seq
    vim.defer_fn(function()
      if active ~= s or s.prompt ~= w or s.seq ~= seq then
        return
      end
      local params = { query = q, symbol = not symbols and old.result.anchor.id or nil }
      client.request(s.cfg, mode, params, function(result, err)
        if active ~= s or s.prompt ~= w or s.seq ~= seq then
          return
        end
        if err then
          hint(err)
          return
        end
        saved = { mode = mode, params = params, result = result }
        raw = q
        hint(#result.items .. (result.truncated and "+" or "") .. " matches")
        draw(s, saved)
      end)
    end, 125)
  end
  api.nvim_create_autocmd(
    { "TextChangedI", "TextChangedP", "TextChanged" },
    { buffer = b, group = s.group, callback = update }
  )
  api.nvim_create_autocmd("WinClosed", {
    pattern = tostring(w),
    group = s.group,
    once = true,
    callback = vim.schedule_wrap(function()
      if active == s and s.prompt == w then
        s.prompt = nil
        s.seq = s.seq + 1
        old.index = original
        draw(s, old)
      end
    end),
  })
  local function map(key, fn)
    vim.keymap.set({ "i", "n" }, key, fn, { buffer = b, nowait = true })
  end
  map("<CR>", function()
    finish(true)
  end)
  for _, key in ipairs({ "<Esc>", "<C-c>" }) do
    map(key, function()
      finish(false)
    end)
  end
  for _, pair in ipairs({ { "<C-n>", 1 }, { "<C-p>", -1 } }) do
    map(pair[1], function()
      if saved and #s.rows > 0 then
        saved.index = math.max(1, math.min(#s.rows, (saved.index or 1) + pair[2]))
        api.nvim_win_set_cursor(s.win, { saved.index, 0 })
        preview(s)
      end
    end)
  end
  update()
  vim.cmd("startinsert!")
end
local function bindings(s)
  local function map(key, fn, desc)
    vim.keymap.set("n", key, function()
      if active == s and s.page then
        fn(current(s), s.page)
      end
    end, { buffer = s.buf, silent = true, nowait = true, desc = desc })
  end
  for _, k in ipairs({ "q", "<Esc>" }) do
    vim.keymap.set("n", k, M.close, { buffer = s.buf, nowait = true })
  end
  local function return_to_list()
    api.nvim_set_current_win(s.win)
    preview(s)
  end
  for _, key in ipairs({ "<Tab>", "p" }) do
    map(key, function(r)
      if r and s.file then
        api.nvim_set_current_win(s.code)
      end
    end, "Browse source")
    vim.keymap.set("n", key, return_to_list, { buffer = s.preview })
  end
  vim.keymap.set("n", "<Esc>", return_to_list, { buffer = s.preview })
  vim.keymap.set("n", "q", M.close, { buffer = s.preview })
  for _, entry in ipairs({ { "<CR>", "relations" }, { "v", "flow" }, { "o", "open" } }) do
    vim.keymap.set("n", entry[1], function()
      if not s.file then
        return
      end
      local pos = require("searchpp.position")(s.file)
      if entry[2] == "open" then
        jump(s, pos)
        return
      end
      api.nvim_set_current_win(s.win)
      load(s, "at", pos, true, entry[2])
    end, { buffer = s.preview })
  end
  local function back()
    local page = table.remove(s.history)
    if page then
      s.seq = s.seq + 1
      draw(s, page)
    else
      M.close()
    end
  end
  for _, k in ipairs({ "h", "<BS>", "<C-o>" }) do
    map(k, back, "Back")
  end
  local function follow(r, p)
    if not r then
      return
    end
    if p.mode == "flow" and r.target.vertex ~= (p.vertex or p.result.anchor) then
      push(s)
      draw(s, { mode = "flow", result = p.result, params = p.params, vertex = r.target.vertex })
    else
      load(s, p.after or "relations", { symbol = r.target.id }, true)
    end
  end
  for _, k in ipairs({ "l", "<CR>" }) do
    map(k, follow, "Explore selected node")
  end
  for _, action in ipairs({ { "v", "flow" }, { "r", "relations" } }) do
    map(action[1], function(r)
      if r then
        load(s, action[2], { symbol = r.target.id }, true)
      end
    end, action[2])
  end
  map("o", function(r)
    if r then
      jump(s, r.pos)
    end
  end, "Open occurrence")
  map("gd", function(r)
    if r then
      jump(s, r.target)
    end
  end, "Go to declaration")
  map("f", function()
    search(s, true)
  end, "Find symbols")
  map("/", function(_, p)
    search(s, p.mode ~= "relations")
  end, "Filter")
  map("<Space>", function(r, p)
    if p.mode == "flow" and r and r.foldable then
      p.fold[r.target.vertex] = not r.expanded
      p.index = api.nvim_win_get_cursor(s.win)[1]
      draw(s, p)
    end
  end, "Toggle flow branch")
  map("0", function(_, p)
    if p.mode == "flow" then
      p.vertex = nil
      p.index = nil
      draw(s, p)
    end
  end, "Graph root")
  for _, pair in ipairs({ { "+", 1 }, { "-", -1 }, { "d", 0 } }) do
    map(pair[1], function(_, p)
      if p.mode ~= "flow" then
        return
      end
      local next = vim.deepcopy(p.params)
      if pair[2] == 0 then
        next.direction = ({ both = "in", ["in"] = "out", out = "both" })[next.direction or "both"]
      else
        next.depth = math.max(1, math.min(32, (next.depth or 10) + pair[2]))
      end
      load(s, "flow", next, true)
    end, "Adjust graph")
  end
  map("L", function(_, p)
    if not p.result.truncated then
      return
    end
    local params = vim.deepcopy(p.params)
    local limit = params.limit or (p.mode == "flow" and 120 or 100)
    if limit >= 500 then
      note("Limit reached. Narrow your filter or focus a different node.")
      return
    end
    params.limit = math.min(500, limit * 2)
    load(s, p.mode, params, true, p.after)
  end, "Load more")
  map("<C-q>", function()
    local list = {}
    for _, r in ipairs(s.rows) do
      table.insert(
        list,
        { filename = r.pos.file, lnum = r.pos.line, col = r.pos.column, text = clean(r.label) }
      )
    end
    if #list > 0 then
      M.close()
      vim.fn.setqflist({}, " ", { title = "Searchpp", items = list })
      vim.cmd("copen")
    end
  end, "Send results to quickfix")
  map("?", function()
    vim.notify(
      "Searchpp\nj/k  select    Enter/l  explore    h/Ctrl-O  back\n/  filter    f  symbols    r  relations    v  flow\nTab  browse source    o  open    gd  declaration    Ctrl-Q  quickfix\nFlow: ← input  → output  ┄ potential  ↩ shared    Space fold\n0  root    d  direction    +/- depth    L  more    q close"
    )
  end, "Show keys")
end
function M.open(cfg, mode, params, after)
  M.close()
  if vim.o.columns < 52 or vim.o.lines < 18 then
    note("Need at least 52 columns and 18 lines")
    return
  end
  paint()
  local s = {
    cfg = cfg,
    origin = api.nvim_get_current_win(),
    buf = buffer(),
    preview = buffer(),
    seq = 0,
    history = {},
    rows = {},
  }
  s.group = api.nvim_create_augroup("SearchppExplorer", { clear = true })
  active = s
  s.code = window(s.preview, true)
  vim.bo[s.preview].syntax = "cpp"
  s.win = window(s.buf, false)
  vim.bo[s.buf].filetype = "searchpp"
  bindings(s)
  api.nvim_create_autocmd("CursorMoved", {
    group = s.group,
    buffer = s.buf,
    callback = function()
      if active == s and s.page then
        preview(s)
      end
    end,
  })
  api.nvim_create_autocmd("VimResized", {
    group = s.group,
    callback = function()
      if vim.o.columns < 52 or vim.o.lines < 18 then
        M.close()
        return
      end
      api.nvim_win_set_config(s.win, config(false))
      api.nvim_win_set_config(s.code, config(true))
      if s.page then
        draw(s, s.page)
      end
    end,
  })
  api.nvim_create_autocmd("WinClosed", {
    group = s.group,
    pattern = { tostring(s.win), tostring(s.code) },
    callback = vim.schedule_wrap(function()
      if active == s then
        M.close()
      end
    end),
  })
  load(s, mode, params, false, after)
end
return M
