-- The options of the map: their names as in the original, from the query and from what a person has saved.
local util = require("./util")

local M = {}

M.booleans = {
    "show_unconnected", "show_cables", "show_logical_connections", "show_single_cable_logical_conns", "show_neighbors",
    "show_circuit", "show_power", "show_wireless", "group_sites", "group_locations", "group_racks", "group_virtualchassis",
    "straight_cables", "draw_termination_labels", "draw_cable_labels",
}
M.cable_types = { "interface", "frontport", "rearport", "poweroutlet", "powerport", "consoleport", "consoleserverport" }
M.label_items = {
    { "devicename", "Device name" }, { "devicetype", "Device type" }, { "role", "Role" }, { "description", "Description" },
    { "primaryipv4", "Primary IPv4" }, { "primaryipv6", "Primary IPv6" }, { "outofbandip", "Out-of-band IP" },
    { "platform", "Platform" }, { "serial", "Serial" }, { "tenant", "Tenant" }, { "site", "Site" }, { "location", "Location" },
    { "rack", "Rack" }, { "virtualchassis", "Virtual chassis" }, { "assettag", "Asset tag" },
}

-- Query parameters that are the map's own; all others filter the devices.
M.own = util.set({ "ignore_cable_type", "node_label_items", "group", "grid_size", "save_coords", "draw_init" })
for _, name in M.booleans do
    M.own[name] = true
end

function M.settings(query)
    local out = {}
    for _, name in M.booleans do
        out[name] = util.is_true(util.first(query, name))
    end
    out.ignore_cable_type = query.ignore_cable_type or {}
    out.node_label_items = query.node_label_items or {}
    local group = util.first(query, "group")
    out.group_id = if group and group ~= "" then group else "default"
    out.grid_size = math.max(math.floor(tonumber(util.first(query, "grid_size")) or 0), 0)
    return out
end

function M.device_filter(query)
    local out = {}
    for name, values in query do
        if not M.own[name] then
            local given = {}
            for _, v in values do
                if v ~= "" then
                    table.insert(given, v)
                end
            end
            if #given > 0 then
                out[name] = if #given == 1 then given[1] else given
            end
        end
    end
    return out
end

-- The person's saved options, or nil. Found by the person's own id only: the type is private, so this code is the guard.
function M.saved()
    if nbx.user.id == 0 then
        return nil
    end
    local fields = {
        "id", "ignore_cable_type", "preselected_device_roles", "preselected_tags", "save_coords", "draw_default_layout",
        "grid_size", "node_label_items",
    }
    for _, name in M.booleans do
        table.insert(fields, name)
    end
    return nbx.list(util.type("individualoptions"), { filter = { user_id = nbx.user.id }, fields = fields, limit = 1 })[1]
end

-- What applies when nothing is saved: cables shown and names under the icons, so that the first map says something.
function M.defaults()
    return { show_cables = true, node_label_items = { "devicename" }, ignore_cable_type = {}, grid_size = 0 }
end

local function append(parts, name, value)
    table.insert(parts, name .. "=" .. util.encode(value))
end

-- The address the menu leads to, from the person's options.
function M.query_string(options): string
    local parts = {}
    local roles = options.preselected_device_roles
    if roles then
        for _, id in roles do
            append(parts, "role_id", id)
        end
    end
    local tags = options.preselected_tags
    if tags and #tags > 0 then
        for _, row in util.rows("extras.tag", { filter = { id = tags }, fields = { "slug" } }) do
            append(parts, "tag", row.slug)
        end
    end
    for _, v in options.ignore_cable_type or {} do
        append(parts, "ignore_cable_type", v)
    end
    if options.save_coords then
        append(parts, "save_coords", "True")
    end
    for _, name in M.booleans do
        if options[name] then
            append(parts, name, "True")
        end
    end
    if (options.grid_size or 0) > 0 then
        append(parts, "grid_size", options.grid_size)
    end
    for _, v in options.node_label_items or {} do
        append(parts, "node_label_items", v)
    end
    append(parts, "draw_init", if options.draw_default_layout then "True" else "False")
    return table.concat(parts, "&")
end

return M
