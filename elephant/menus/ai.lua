Name = "ai"
NamePretty = "Pamela"
Icon = "system-search"
Cache = false
FixedOrder = true
MinScore = 0
HideFromProviderlist = false
Description = "Ask Pamela"
SearchName = false

Actions = {
    ask = "lua:Ask",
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
    ["pamela"] = true,
    ["@pamela"] = true,
    ["@pi"] = true,
    ["llm"] = true,
    ["instalar"] = true,
    ["install"] = true,
    ["ajuda"] = true,
    ["ask pamela"] = true,
    ["pamela ai"] = true,
}

function GetEntries()
    return {
        {
            Text = "Ask Pamela",
            Value = "ask",
            Icon = "system-search",
            Keywords = { "pamela", "@pamela", "@pi", "pi", "ia", "ai", "llm", "instalar", "install", "ask", "ajuda" },
        },
    }
end

local function launch_ivy_pi(args_str)
    os.execute(
        "sh -c 'bin=$(command -v pamela || printf %s \"$HOME/.local/bin/pamela\"); "
        .. "exec \"$bin\" "
        .. args_str
        .. "' >/dev/null 2>&1 &"
    )
end

local function strip_prefix(q)
    local lower = string.lower(q)
    for _, prefix in ipairs({ "@pamela", "@pi", "pamela" }) do
        if lower:sub(1, #prefix) == prefix and q:sub(#prefix + 1, #prefix + 1):match("%s") then
            return trim(q:sub(#prefix + 1))
        end
    end
    return q
end

function Ask(value, args, query)
    local q = trim(args or "")
    if q == "" then
        local q_raw = trim(query or "")
        if q_raw ~= "" and not trigger_words[string.lower(q_raw)] then
            q = q_raw
        end
    end
    q = strip_prefix(q)
    if q == "" then
        launch_ivy_pi("--chat")
        return
    end
    launch_ivy_pi("--chat --hex " .. to_hex(q))
end
