Name = "ai"
NamePretty = "Pamela"
Icon = "system-search"
Cache = false
FixedOrder = true
MinScore = 0
HideFromProviderlist = false
Description = "Ask Pamela (AI command assistant) for Arch Linux commands"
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
    ["pamela"] = true,
    ["@pamela"] = true,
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
            Subtext = "Press Enter to ask Pamela (or type @pamela / $ <request>)",
            Value = "ask",
            Icon = "system-search",
            Keywords = { "pamela", "@pamela", "ia", "ai", "llm", "instalar", "install", "ask", "ajuda" },
        },
    }
end

local function launch_ivy_ai(args_str)
    os.execute(
        "sh -c 'bin=$(command -v ivy-ai || printf %s \"$HOME/.local/bin/ivy-ai\"); "
        .. "exec \"$bin\" "
        .. args_str
        .. "' >/dev/null 2>&1 &"
    )
end

function Ask(value, args, query)
    local q = trim(args or "")
    if q == "" then
        local q_raw = trim(query or "")
        if q_raw ~= "" and not trigger_words[string.lower(q_raw)] then
            q = q_raw
        end
    end
    if string.lower(q):sub(1, 7) == "@pamela" and q:sub(8, 8):match("%s") then
        q = trim(q:sub(8))
    end
    if q == "" then
        launch_ivy_ai("--prompt-dmenu")
        return
    end
    launch_ivy_ai("--hex " .. to_hex(q))
end
