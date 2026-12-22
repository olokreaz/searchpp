return function(file)
  local pos = vim.api.nvim_win_get_cursor(0)
  local line = vim.api.nvim_get_current_line()
  local col = pos[2] + 1
  local function ident(i)
    local b = line:byte(i)
    return b and (b >= 128 or line:sub(i, i):match("[%w_]"))
  end
  if ident(col) then
    while col > 1 and ident(col - 1) do
      col = col - 1
    end
  end
  return { file = file, line = pos[1], column = col }
end
