Name = "ai"
NamePretty = "Pi"
Icon = "system-search"
Cache = false
FixedOrder = true
MinScore = 0
HideFromProviderlist = false
Description = "Ask Pi (Arch Linux agent, FreeAI + arch-mcp) or open Pi Roam (web)"
SearchName = false

Actions = {
    ask = "lua:Ask",
    roam = "lua:Roam",
    terminal = "lua:AskTerminal",
}

local function to_hex(str)
    return (str:gsub(".", function(c)
        return string.format("%02x", string.byte(c))
    end))
end

local function trim(s)
    return (s:gsub("^%s+", ""):gsub("%s+$", ""))
end

local trigger_words = {
    ["ia"] = true,
    ["ai"] = true,
    ["ask"] = true,
    ["pi"] = true,
    ["roam"] = true,
    ["arch"] = true,
    ["pamela"] = true,
    ["@pamela"] = true,
    ["@pi"] = true,
    ["llm"] = true,
    ["instalar"] = true,
    ["install"] = true,
    ["ajuda"] = true,
    ["ask pi"] = true,
    ["ask pamela"] = true,
    ["pamela ai"] = true,
    ["pi roam"] = true,
}

function GetEntries()
    return {
        {
            Text = "Ask Pi",
            Subtext = "Opens the Pamela chat popup (dark messenger, like Spotlight) — Arch agent with arch-mcp; or type @pi / $ <request>",
            Value = "ask",
            Icon = "system-search",
            Keywords = { "pi", "@pi", "pamela", "ia", "ai", "llm", "instalar", "install", "arch", "ask", "ajuda" },
        },
        {
            Text = "Open Pi Roam",
            Subtext = "Pi Roam web UI (messenger-style sessions) at http://localhost:8799",
            Value = "roam",
            Icon = "web-browser",
            Keywords = { "roam", "pi roam", "web", "messenger", "chat" },
        },
        {
            Text = "Ask Pi (terminal)",
            Subtext = "Pi CLI TUI in a terminal (fallback, with arch-mcp)",
            Value = "terminal",
            Icon = "utilities-terminal",
            Keywords = { "terminal", "tui", "cli", "console" },
        },
    }
end

local function launch_ivy_pi(args_str)
    os.execute(
        "sh -c 'bin=$(command -v ivy-pi || printf %s \"$HOME/.local/bin/ivy-pi\"); "
        .. "exec \"$bin\" "
        .. args_str
        .. "' >/dev/null 2>&1 &"
    )
end

local function strip_prefix(q)
    local lower = string.lower(q)
    for _, prefix in ipairs({ "@pamela", "@pi", "pamela", "pi roam" }) do
        if lower:sub(1, #prefix) == prefix and q:sub(#prefix + 1, #prefix + 1):match("%s") then
            return trim(q:sub(#prefix + 1))
        end
    end
    return q
end

local function entry_query(args, query)
    local q = trim(args or "")
    if q == "" then
        local q_raw = trim(query or "")
        if q_raw ~= "" and not trigger_words[string.lower(q_raw)] then
            q = q_raw
        end
    end
    return strip_prefix(q)
end

function Ask(value, args, query)
    -- Walker dispatches Return to the default action ("ask") regardless of
    -- the selected entry, so route the other entries here by their Value.
    -- Ask Pi = native graphical chat popup (ivy-pi-chat, dark like Spotlight).
    if value == "roam" then
        Roam(value, args, query)
        return
    end
    if value == "terminal" then
        AskTerminal(value, args, query)
        return
    end
    local q = entry_query(args, query)
    if q == "" then
        launch_ivy_pi("--chat")
        return
    end
    launch_ivy_pi("--chat --hex " .. to_hex(q))
end

function AskTerminal(value, args, query)
    local q = entry_query(args, query)
    if q == "" then
        launch_ivy_pi("--terminal --prompt-dmenu")
        return
    end
    launch_ivy_pi("--terminal --hex " .. to_hex(q))
end

function Roam(value, args, query)
    local q = trim(args or "")
    if q == "" then
        local q_raw = trim(query or "")
        if q_raw ~= "" and not trigger_words[string.lower(q_raw)] then
            q = q_raw
        end
    end
    q = strip_prefix(q)
    if q == "" then
        launch_ivy_pi("--roam")
    else
        launch_ivy_pi("--roam --hex " .. to_hex(q))
    end
end
