-- Topology Views: the pages and API addresses of netbox-topology-views.
local util = require("./util")
local options = require("./options")

local first, is_true = util.first, util.is_true
local HOME = util.home
local VIEW = { "dcim.view_site", "dcim.view_device" }
local OWN_OPTIONS = util.type("individualoptions")
local MAY_KEEP = "netbox_topology_views.change_individualoptions"

local function saving(asked: boolean): boolean
    return nbx.setting("allow_coordinates_saving") and (asked or nbx.setting("always_save_coordinates"))
end

local function map_data(query)
    if not (nbx.can("view", "dcim.device") and nbx.can("view", "dcim.site")) then
        nbx.fail(403, "You may not view devices and sites")
    end
    local graph = require("./graph")
    local data = graph.build(options.device_filter(query), options.settings(query))
    data.save = saving(is_true(first(query, "save_coords")))
    -- The map then lays itself out; the page says why, once.
    if not (nbx.can("view", util.type("coordinategroup")) and nbx.can("view", util.type("coordinate"))) then
        data.note = "Saved positions are not visible to you"
    end
    return data
end

-- --- the map ---

local HELP = {
    show_unconnected = "Also devices without a connection",
    show_cables = "Cables between the devices",
    show_logical_connections = "Connections through patch panels, from end to end",
    show_single_cable_logical_conns = "Logical connections also where one cable says the same",
    show_neighbors = "Add the devices at the other end",
    show_circuit = "Circuits of the sites; they are not filtered",
    show_power = "Power panels and feeds of the sites; they are not filtered",
}
local TOGGLES = {
    show = {
        { "show_cables", "Cables" }, { "show_logical_connections", "Logical connections" }, { "show_wireless", "Wireless links" },
        { "show_circuit", "Circuits" }, { "show_power", "Power" }, { "show_neighbors", "Neighbors" }, { "show_unconnected", "Unconnected" },
    },
    group = { { "group_sites", "Sites" }, { "group_locations", "Locations" }, { "group_racks", "Racks" }, { "group_virtualchassis", "Virtual chassis" } },
    draw_options = {
        { "straight_cables", "Straight lines" }, { "draw_cable_labels", "Cable labels" }, { "draw_termination_labels", "Port names" },
        { "show_single_cable_logical_conns", "Redundant logical" },
    },
}
-- The device filters offered in the panel: query name, label, type, the field shown.
local FILTERS = {
    { "site_id", "Site", "dcim.site" }, { "location_id", "Location", "dcim.location" }, { "rack_id", "Rack", "dcim.rack" },
    { "role_id", "Role", "dcim.devicerole" }, { "tag", "Tag", "extras.tag" }, { "status", "Status" },
    { "region_id", "Region", "dcim.region" }, { "site_group_id", "Site group", "dcim.sitegroup" },
    { "manufacturer_id", "Manufacturer", "dcim.manufacturer" }, { "device_type_id", "Device type", "dcim.devicetype", "model" },
    { "platform_id", "Platform", "dcim.platform" }, { "tenant_id", "Tenant", "tenancy.tenant" },
}
local STATUSES = {
    { "active", "Active" }, { "planned", "Planned" }, { "staged", "Staged" }, { "offline", "Offline" }, { "failed", "Failed" },
    { "inventory", "Inventory" }, { "decommissioning", "Decommissioning" },
}

local function pick(name: string, label: string, list, chosen)
    local on = util.set(chosen or {})
    local out, count = {}, 0
    for _, c in list do
        local value = tostring(c[1])
        if on[value] then
            count += 1
        end
        table.insert(out, { value = value, label = c[2], checked = on[value] == true })
    end
    return { name = name, label = label, choices = json.array(out), count = count }
end

local function panel(query)
    local data = { hidden = {}, show = {}, group = {}, draw_options = {}, filters = {}, lists = {}, groups = {} }
    local offered = { q = true, group = true, grid_size = true, draw_init = true, save_coords = true, node_label_items = true, ignore_cable_type = true }
    for section, toggles in TOGGLES do
        for _, t in toggles do
            offered[t[1]] = true
            table.insert(data[section], { name = t[1], label = t[2], help = HELP[t[1]] or "", checked = is_true(first(query, t[1])) })
        end
    end
    for _, f in FILTERS do
        local name, label, type, field = f[1], f[2], f[3], f[4] or "name"
        local list = {}
        if not type then
            list = STATUSES
        else
            local value = if name == "tag" then "slug" else "id"
            for _, row in util.rows(type, { fields = { "id", value, field }, order = field }) do
                table.insert(list, { row[value], row[field] })
            end
        end
        offered[name] = true
        if #list > 0 then
            table.insert(data.filters, pick(name, label, list, query[name]))
        end
    end
    table.insert(data.lists, pick("node_label_items", "Node labels", options.label_items, query.node_label_items))
    local types = {}
    for _, t in options.cable_types do
        table.insert(types, { t, t })
    end
    table.insert(data.lists, pick("ignore_cable_type", "Ignore cable ends", types, query.ignore_cable_type))

    -- Other filters of the address stay when the panel is sent again.
    local others = {}
    for name in query do
        if not offered[name] then
            table.insert(others, name)
        end
    end
    table.sort(others)
    for _, name in others do
        for _, value in query[name] do
            table.insert(data.hidden, { name = name, value = value })
        end
    end

    local chosen = first(query, "group") or ""
    table.insert(data.groups, { id = "", name = "default", selected = chosen == "" or chosen == "default" })
    for _, row in util.rows(util.type("coordinategroup"), { fields = { "id", "name" }, order = "name" }) do
        if row.name ~= "default" then
            table.insert(data.groups, { id = tostring(row.id), name = row.name, selected = chosen == tostring(row.id) })
        end
    end

    for key, list in data do
        data[key] = json.array(list)
    end
    return data
end

nbx.page("", function(req)
    return { redirect = HOME .. "topology/" }
end)

nbx.page("topology/", {
    title = "Topology", needs = VIEW,
    scripts = { "vis-network.min.js", "topology.js" }, styles = { "topology.css" },
}, function(req)
    local query = req.query
    if next(query) == nil then
        -- From the menu: the person's own options say what to show.
        if nbx.user.id == 0 then
            return { redirect = HOME .. "topology/?draw_init=False" }
        end
        return { redirect = HOME .. "topology/?" .. options.query_string(options.saved() or options.defaults()) }
    end
    local data = panel(query)
    data.draw = is_true(first(query, "draw_init") or "true")
    data.q = first(query, "q") or ""
    data.grid_size = options.settings(query).grid_size
    data.saving = nbx.setting("allow_coordinates_saving")
    data.always_save = data.saving and nbx.setting("always_save_coordinates")
    data.save_coords = saving(is_true(first(query, "save_coords")))
    data.warning = if is_true(first(query, "save_coords")) and not data.saving then "Coordinate saving not allowed. Setting has been overridden" else ""
    data.can_keep = nbx.user.id ~= 0 and nbx.can("change", OWN_OPTIONS)
    data.message = ""
    return { template = "topology.html", data = data }
end)

nbx.api("GET", "topology/", function(req)
    return { json = map_data(req.query) }
end)

nbx.api("GET", "xml-export/", function(req)
    if next(req.query) == nil then
        return { status = 400, json = { status = "Missing or malformed request parameters" } }
    end
    local data = map_data(req.query)
    local xml = if data.empty then "" else require("./export").xml(data)
    return { file = xml, type = "application/xml; charset=utf-8", name = "topology.xml" }
end)

-- --- positions of dragged nodes ---

local NODE_TYPES = {
    [""] = { "dcim.device", "coordinate" }, c = { "circuits.circuit", "circuitcoordinate" },
    p = { "dcim.powerpanel", "powerpanelcoordinate" }, f = { "dcim.powerfeed", "powerfeedcoordinate" },
}

local function answer(status: number, text: string)
    return { status = status, json = { status = text } }
end

local function integer(value): number?
    local n = if typeof(value) == "number" then value elseif typeof(value) == "string" then tonumber(value) else nil
    if not n or n ~= n or math.abs(n) > 2147483647 then
        return nil
    end
    return if n < 0 then math.ceil(n) else math.floor(n)
end

nbx.api("PATCH", "save-coords/save_coords/", function(req)
    if not nbx.setting("allow_coordinates_saving") then
        return answer(403, "not allowed to save coords")
    end
    if nbx.user.id == 0 then
        nbx.fail(403, "Sign in to save positions")
    end
    local body = if typeof(req.body) == "table" and req.body ~= json.null then req.body else {}
    local node = tostring(body.node_id or "")
    local prefix, id = "", node
    if not string.match(node, "^%d+$") then
        prefix, id = string.sub(node, 1, 1), string.sub(node, 2)
    end
    local kind = NODE_TYPES[prefix]
    if not kind or not string.match(id, "^%d+$") then
        return answer(400, "invalid node_id in body")
    end
    local target = tonumber(id)
    if not (nbx.can("view", kind[1]) and nbx.get(kind[1], target)) then
        return answer(400, "invalid node_id in body")
    end

    local groups, group = util.type("coordinategroup"), body.group
    local group_id = nil
    if group == nil or group == json.null or group == "default" then
        if not nbx.can("view", groups) then
            return answer(403, "saved positions are not visible to you")
        end
        local found = util.rows(groups, { filter = { name = "default" }, fields = { "id" } })[1]
        if not found and not nbx.can("add", groups) then
            return answer(403, "the group default does not exist yet; someone who may add coordinate groups must create it")
        end
        group_id = if found then found.id else nbx.create(groups, {
            name = "default",
            description = "Automatically generated default group. If you delete this group, all default coordinates are gone for good but the group itself will be re-created.",
        })
    elseif string.match(tostring(group), "^%d+$") and nbx.can("view", groups) and nbx.get(groups, tonumber(group)) then
        group_id = tonumber(group)
    else
        return answer(400, "invalid group in body")
    end

    local x, y = integer(body.x), integer(body.y)
    if not (x and y) then
        return answer(400, "Coordinates could not be saved.")
    end
    local type = util.type(kind[2])
    local stored = util.rows(type, { filter = { device_id = target, group_id = group_id }, fields = { "id" } })[1]
    if not nbx.can(if stored then "change" else "add", type) then
        nbx.fail(403, "You may not save this position")
    end
    if stored then
        nbx.update(type, stored.id, { x = x, y = y })
    else
        nbx.create(type, { device = target, group = group_id, x = x, y = y })
    end
    return answer(200, "saved coords")
end)

-- --- pictures of roles ---

local IMAGE_NEEDS = { "dcim.view_site", "dcim.view_devicerole", "dcim.add_devicerole", "dcim.change_devicerole" }

nbx.page("images/", { title = "Images", needs = IMAGE_NEEDS, scripts = { "pages.js" }, styles = { "topology.css" } }, function(req)
    return { template = "images.html", data = require("./pictures").page() }
end)

nbx.api("POST", "images/save/", function(req)
    return require("./pictures").save(req.body)
end)

-- --- individual options ---

local function chosen_ids(values, type: string): { number }?
    local visible = {}
    for _, row in util.rows(type, { fields = { "id" } }) do
        visible[tostring(row.id)] = row.id
    end
    local out = {}
    for _, v in values or {} do
        if not visible[v] then
            return nil
        end
        table.insert(out, visible[v])
    end
    return json.array(out)
end

local function only(values, allowed): { string }?
    local out = {}
    for _, v in values or {} do
        if not allowed[v] then
            return nil
        end
        table.insert(out, v)
    end
    return json.array(out)
end

-- The person's options from a form: the options page's, or the panel of the map (from=map).
local function from_form(form, saved)
    local from_map = first(form, "from") == "map"
    local labels = {}
    for _, item in options.label_items do
        labels[item[1]] = true
    end
    local roles, tags = form.preselected_device_roles, form.preselected_tags
    if from_map then
        roles, tags = form.role_id, {}
        if form.tag then
            for _, row in util.rows("extras.tag", { filter = { slug = form.tag }, fields = { "id" } }) do
                table.insert(tags, tostring(row.id))
            end
        end
    end
    local grid = tonumber(first(form, "grid_size") or "0")
    local values = {
        ignore_cable_type = only(form.ignore_cable_type, util.set(options.cable_types)),
        node_label_items = only(form.node_label_items, labels),
        preselected_device_roles = chosen_ids(roles, "dcim.devicerole"),
        preselected_tags = chosen_ids(tags, "extras.tag"),
        grid_size = if grid and grid == math.floor(grid) and grid >= 0 and grid <= 1000 then grid else nil,
    }
    for _, name in { "ignore_cable_type", "node_label_items", "preselected_device_roles", "preselected_tags", "grid_size" } do
        if values[name] == nil then
            return nil
        end
    end
    for _, name in options.booleans do
        values[name] = is_true(first(form, name))
    end
    -- The panel has no box for this when saving positions is off: what is saved stays.
    values.save_coords = if from_map and not nbx.setting("allow_coordinates_saving") then saved ~= nil and saved.save_coords == true else is_true(first(form, "save_coords"))
    -- "Save as default" on the map means: draw this when I come back.
    values.draw_default_layout = from_map or is_true(first(form, "draw_default_layout"))
    return values
end

local FORM = {
    { "save_coords", "Save positions" }, { "show_unconnected", "Unconnected" }, { "show_cables", "Cables" },
    { "show_wireless", "Wireless links" }, { "show_logical_connections", "Logical connections" },
    { "show_single_cable_logical_conns", "Redundant logical" }, { "show_neighbors", "Neighbors" },
}
local FORM_DRAW = {
    { "draw_default_layout", "Draw at once" }, { "straight_cables", "Straight lines" }, { "draw_cable_labels", "Cable labels" },
    { "draw_termination_labels", "Port names" }, { "group_sites", "Group sites" }, { "group_locations", "Group locations" },
    { "group_racks", "Group racks" }, { "group_virtualchassis", "Group virtual chassis" },
}
local FORM_OTHER = { { "show_circuit", "Circuits" }, { "show_power", "Power" } }

-- A list with nothing to tick, such as the tags where there are none, is not shown.
local function with_choices(lists)
    local out = {}
    for _, list in lists do
        if #list.choices > 0 then
            table.insert(out, list)
        end
    end
    return json.array(out)
end

local function options_form(saved, message: string, wrong: boolean)
    local mine = saved or {}
    local function ticks(list)
        local out = {}
        for _, t in list do
            table.insert(out, { name = t[1], label = t[2], help = HELP[t[1]] or "", checked = mine[t[1]] == true })
        end
        return json.array(out)
    end
    local function chosen(list)
        local out = {}
        for _, v in list or {} do
            table.insert(out, tostring(v))
        end
        return out
    end
    local types = {}
    for _, t in options.cable_types do
        table.insert(types, { t, t })
    end
    local roles, tags = {}, {}
    for _, row in util.rows("dcim.devicerole", { fields = { "id", "name" }, order = "name" }) do
        table.insert(roles, { row.id, row.name })
    end
    for _, row in util.rows("extras.tag", { fields = { "id", "name" }, order = "name" }) do
        table.insert(tags, { row.id, row.name })
    end
    return {
        message = message, wrong = wrong, show = ticks(FORM), draw = ticks(FORM_DRAW), other = ticks(FORM_OTHER),
        grid_size = mine.grid_size or 0,
        lists = with_choices({
            pick("preselected_device_roles", "Preselected roles", roles, chosen(mine.preselected_device_roles)),
            pick("preselected_tags", "Preselected tags", tags, chosen(mine.preselected_tags)),
            pick("node_label_items", "Node labels", options.label_items, mine.node_label_items),
            pick("ignore_cable_type", "Ignore cable ends", types, mine.ignore_cable_type),
        }),
    }
end

nbx.page("individualoptions/", {
    title = "Individual Options", needs = { MAY_KEEP }, scripts = { "pages.js" }, styles = { "topology.css" },
}, function(req)
    if nbx.user.id == 0 then
        nbx.fail(403, "Sign in to keep options")
    end
    local saved = options.saved()
    if req.method ~= "POST" then
        local done = first(req.query, "saved") ~= nil
        return { template = "options.html", data = options_form(saved, if done then "Options have been saved" else "", false) }
    end
    local values = from_form(req.form, saved)
    if not values then
        return { status = 400, template = "options.html", data = options_form(saved, "A value is not one of the choices", true) }
    end
    if saved then
        nbx.update(OWN_OPTIONS, saved.id, values)
    else
        values.user = nbx.user.id
        nbx.create(OWN_OPTIONS, values)
    end
    return { redirect = HOME .. "individualoptions/?saved=1" }
end)
