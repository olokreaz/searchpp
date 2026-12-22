-- Keep vertex IDs (including the call stack) independent of canonical symbol IDs.
return function(page)
  local g = page.result
  local nodes = {}
  local root = page.vertex or g.anchor
  for i, v in ipairs(g.vertices) do
    nodes[v.vertex] = { symbol = v, idx = i, incoming = {}, outgoing = {} }
  end
  for _, a in ipairs(g.arcs) do
    table.insert(nodes[a.to].incoming, a)
    table.insert(nodes[a.from].outgoing, a)
  end
  local anchor = nodes[root]
  local rows = {
    {
      target = anchor.symbol,
      pos = anchor.symbol,
      hl = "Accent",
      label = " ◉ #" .. anchor.idx .. "  " .. anchor.symbol.name,
      detail = anchor.symbol.type,
    },
  }
  local seen = { [root] = true }
  local links = {}
  for _, dir in ipairs({ "incoming", "outgoing" }) do
    for _, e in ipairs(anchor[dir]) do
      table.insert(links, { edge = e, dir = dir })
    end
  end
  page.fold = page.fold or {}
  local function branch(edge, dir, prefix, last, depth)
    local incoming = dir == "incoming"
    local key = incoming and edge.from or edge.to
    local node = nodes[key]
    local v = node.symbol
    local children = node[dir]
    local expanded = page.fold[key]
    if expanded == nil then
      expanded = depth < 3
    end
    local shared = seen[key]
    local foldable = not shared and #children > 0
    local marker = shared and "↩" or foldable and (expanded and "▾" or "▸") or "·"
    local arrow = (last and "└" or "├")
      .. (edge.potential and "┄" or "─")
      .. (incoming and "←" or "→")
    local label = prefix .. arrow .. " " .. marker .. " #" .. node.idx .. " " .. v.name
    local detail = vim.fs.basename(v.file) .. ":" .. v.line
    table.insert(rows, {
      pos = v,
      target = v,
      edge = edge,
      label = label,
      detail = detail,
      hl = edge.potential and "Maybe" or incoming and "In" or "Out",
      foldable = foldable,
      expanded = expanded,
    })
    if shared then
      return
    end
    seen[key] = true
    if expanded then
      for i, next in ipairs(children) do
        branch(next, dir, prefix .. (last and "   " or "│  "), i == #children, depth + 1)
      end
    end
  end
  for i, link in ipairs(links) do
    branch(link.edge, link.dir, " ", i == #links, 1)
  end
  return rows, 1
end
