-- The pictures of the nodes: the plugin's own icons by the role, or the picture given to a role on the Images page.
local util = require("./util")
local icons = require("./icons")

local M = {}

-- The pictures of the original, static/img.
M.pictures = string.split("access-switch backhaul backup cable-doubler camera-server camera circuit console-server core-router core-switch database-server database dect-station desktop distribution-switch docking-station environment-monitor fire-alarm-control-panel firewall fo-patch-panel intrusion-alarm-system kvm-over-ip kvm load-balancer mobile-phone modem network-socket notebook pabx patch-panel pdu phone power-panel power-units printer provider-networks proxy role-unknown router server siem storage switch time-recording-terminal ups usb-lan-adapter wan-network wireless-ap", " ")

local STATIC = util.home .. "static/"
-- The path is kept as the original keeps it.
local STORED = "netbox_topology_views/"
M.kinds = { ["dcim.powerpanel"] = "power-panel", ["dcim.powerfeed"] = "power-feed", ["circuits.circuit"] = "circuit" }

-- Words in a role's slug and the icon they stand for; the first that is found wins.
local WORDS = {
    { "firewall", "firewall" }, { "patch", "patch-panel" }, { "load", "load-balancer" }, { "console", "console-server" },
    { "pdu", "pdu" }, { "ups", "ups" }, { "wireless", "wireless" }, { "access-point", "wireless" }, { "wlan", "wireless" },
    { "camera", "camera" }, { "phone", "phone" }, { "router", "router" }, { "switch", "switch" }, { "storage", "storage" },
    { "server", "server" }, { "modem", "modem" }, { "desktop", "desktop" }, { "workstation", "desktop" }, { "notebook", "desktop" },
}

function M.icon(slug: string?): string
    if not slug then
        return "unknown"
    end
    if icons[slug] then
        return slug
    end
    if slug == "ap" then
        return "wireless"
    end
    for _, word in WORDS do
        if string.find(slug, word[1], 1, true) then
            return word[2]
        end
    end
    return "unknown"
end

local function known()
    local out = {}
    for _, name in M.pictures do
        out[STORED .. "img/" .. name .. ".svg"] = { STATIC .. "img/" .. name .. ".svg", false }
    end
    for name in icons do
        out[STORED .. "icons/" .. name .. ".svg"] = { STATIC .. "icons/" .. name .. ".svg", true }
    end
    return out
end

local function key(content_type, object_id): string
    return `{content_type}:{object_id or ""}`
end

-- The role images that are saved. Everyone who sees the map sees them.
local function assigned()
    local out = {}
    for _, row in nbx.list(util.type("roleimage"), { fields = { "id", "content_type", "object_id", "image" } }) do
        out[key(row.content_type, row.object_id)] = row
    end
    return out
end

-- A function (type, role id, role slug) -> address of the picture, whether it is one of the single-coloured icons, icon name.
function M.resolver()
    local files, saved = known(), assigned()
    return function(type: string, role: number?, slug: string?)
        local row = saved[key(type, role)]
        local icon = M.icon(M.kinds[type] or slug)
        local file = row and files[row.image]
        if file then
            return file[1], file[2], icon
        end
        return STATIC .. "icons/" .. icon .. ".svg", true, icon
    end
end

local KIND_NAMES = { { "dcim.powerpanel", "Power Panel", "amber" }, { "dcim.powerfeed", "Power Feed", "pink" }, { "circuits.circuit", "Circuit", "sky" } }

-- What the Images page shows: every role the person may see and the three other kinds of node, each with its picture.
function M.page()
    local files, saved, resolve = known(), assigned(), M.resolver()
    local choices = {}
    for _, name in M.pictures do
        table.insert(choices, { path = "img/" .. name .. ".svg", name = name })
    end
    local own = {}
    for name in icons do
        table.insert(own, name)
    end
    table.sort(own)
    for _, name in own do
        table.insert(choices, { path = "icons/" .. name .. ".svg", name = name .. " (icon)" })
    end

    local roles = {}
    local function add(id, name, type, role, slug, colour: string)
        local url, own = resolve(type, role, slug)
        local row = saved[key(type, role)]
        local chosen = if row and files[row.image] then string.sub(row.image, #STORED + 1) else ""
        local own_choices = {}
        for _, c in choices do
            table.insert(own_choices, { path = c.path, name = c.name, selected = c.path == chosen })
        end
        table.insert(roles, { id = id, name = name, image = url, own = own, colour = colour, unset = chosen == "", choices = json.array(own_choices) })
    end
    for _, role in util.rows("dcim.devicerole", { fields = { "id", "name", "slug", "color" } }) do
        local colour = if role.color and role.color ~= "" then "#" .. role.color else "var(--violet)"
        add(tostring(role.id), role.name, "dcim.devicerole", role.id, role.slug, colour)
    end
    for _, kind in KIND_NAMES do
        add("ct" .. kind[1], kind[2], kind[1], nil, nil, `var(--{kind[3]})`)
    end
    table.sort(roles, function(a, b)
        if a.name ~= b.name then
            return a.name < b.name
        end
        return a.id < b.id
    end)
    local shown = {}
    for _, name in M.pictures do
        table.insert(shown, { name = name, url = STATIC .. "img/" .. name .. ".svg" })
    end
    return { roles = json.array(roles), pictures = json.array(shown), static = STATIC }
end

-- POST images/save/: {role id or "ct<type>": address of a picture of the plugin}.
function M.save(body)
    if not (nbx.can("change", "dcim.devicerole") and nbx.can("add", "dcim.devicerole")) then
        return { status = 403, json = { status = "Permission denied" } }
    end
    if typeof(body) ~= "table" or body == json.null or #body > 0 then
        return { status = 400, json = { status = "Missing or malformed request body" } }
    end
    local files = known()
    local may = {}
    for _, role in util.rows("dcim.devicerole", { action = "change", fields = { "id" } }) do
        may[tostring(role.id)] = role.id
    end
    local saved = assigned()
    local writes = {}
    for k, url in body do
        -- Only the plugin's own files, named by the address the page shows.
        local path = if typeof(url) == "string" and string.sub(url, 1, #STATIC) == STATIC then STORED .. string.sub(url, #STATIC + 1) else nil
        if not (path and files[path]) then
            return { status = 400, json = { status = "Invalid image path" } }
        end
        if may[k] then
            table.insert(writes, { "dcim.devicerole", may[k], path })
        elseif M.kinds[string.sub(tostring(k), 3)] and string.sub(tostring(k), 1, 2) == "ct" then
            table.insert(writes, { string.sub(k, 3), nil, path })
        else
            return { status = 400, json = { status = `Got unknown device role or type: {k}` } }
        end
    end
    for _, w in writes do
        local type, role, path = w[1], w[2], w[3]
        local row = saved[key(type, role)]
        if row then
            nbx.update(util.type("roleimage"), row.id, { image = path })
        else
            nbx.create(util.type("roleimage"), { content_type = type, object_id = role, image = path })
        end
    end
    return { json = { status = "Ok" } }
end

return M
