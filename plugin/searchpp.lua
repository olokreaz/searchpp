if vim.g.loaded_searchpp then
  return
end
vim.g.loaded_searchpp = true
local function command(name, fn, nargs, desc)
  vim.api.nvim_create_user_command("Searchpp" .. name, function(o)
    require("searchpp")[fn](o.args)
  end, { nargs = nargs, desc = desc })
end
command("", "inspect", "?", "Inspect the symbol under the cursor or a qualified name")
command("Find", "find", "*", "Search indexed C++ symbols")
command("Flow", "flow", "?", "Explore value flow at the cursor or by name")
command("Index", "index", 0, "Incrementally index the configured compilation database")
command("Stop", "stop", 0, "Close the explorer and stop its query process")
command("Stats", "stats", 0, "Show counts for the active index")
