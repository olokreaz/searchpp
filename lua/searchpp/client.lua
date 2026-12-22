local M = {}
local current, seq = nil, 0
local function fail(c, message)
  local list = c.pending
  c.pending = {}
  for _, cb in pairs(list) do
    cb(nil, message)
  end
end
function M.stop()
  local c = current
  current = nil
  if c then
    vim.fn.jobstop(c.job)
    fail(c, "Searchpp stopped")
  end
end
local function start(cmd, db)
  if current and current.cmd == cmd and current.db == db then
    return current
  end
  M.stop()
  if vim.fn.filereadable(db) == 0 then
    error("Index not found: " .. db .. "  Run :SearchppIndex first.", 0)
  end
  local c = { cmd = cmd, db = db, pending = {}, partial = {}, err = "" }
  c.job = vim.fn.jobstart({ cmd, db, "serve" }, {
    on_stdout = function(_, data)
      if current ~= c then
        return
      end
      table.insert(c.partial, data[1])
      if #data == 1 then
        return
      end
      data[1] = table.concat(c.partial)
      c.partial = { data[#data] }
      for i = 1, #data - 1 do
        local ok, r = pcall(vim.json.decode, data[i])
        if not ok or type(r) ~= "table" or r.jsonrpc ~= "2.0" then
          fail(c, "Malformed IPC response")
          M.stop()
          return
        end
        local cb = c.pending[r.id]
        c.pending[r.id] = nil
        if cb then
          vim.schedule(function()
            cb(r.result, r.error and r.error.message)
          end)
        end
      end
    end,
    on_stderr = function(_, data)
      c.err = (c.err .. table.concat(data, "\n")):sub(-2048)
    end,
    on_exit = function(_, status)
      if current == c then
        current = nil
        vim.schedule(function()
          fail(c, c.err ~= "" and c.err or "Searchpp exited (" .. status .. ")")
        end)
      end
    end,
  })
  if c.job <= 0 then
    error("Cannot start " .. cmd, 0)
  end
  current = c
  return c
end
function M.request(cfg, method, params, cb)
  local ok, c = pcall(start, cfg.cmd, cfg.db)
  if not ok then
    cb(nil, c)
    return
  end
  seq = seq + 1
  local id = seq
  local request = vim.json.encode({
    jsonrpc = "2.0",
    method = method,
    params = params or vim.empty_dict(),
    id = id,
  })
  c.pending[id] = cb
  local sent, n = pcall(vim.fn.chansend, c.job, request .. "\n")
  if not sent or n == 0 then
    c.pending[id] = nil
    cb(nil, "IPC write failed")
    M.stop()
  end
end
return M
