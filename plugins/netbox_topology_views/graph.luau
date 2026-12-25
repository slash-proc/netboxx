-- The data of the map, as get_topology_data of the original gives it, read with the person's rights.
local util = require("./util")
local pictures = require("./pictures")

local M = {}
local rows, by_id, set = util.rows, util.by_id, util.set

local DEVICE_FIELDS = {
    "id", "name", "site", "site.name", "location", "location.name", "rack", "rack.name", "virtual_chassis",
    "virtual_chassis.name", "role", "role.name", "role.slug", "role.color", "device_type", "device_type.model", "serial",
    "asset_tag", "description", "position", "face", "primary_ip4.address", "primary_ip6.address", "oob_ip.address",
    "platform.name", "tenant.name", "custom_fields",
}
-- Ends that count for neighbours, and all ends a cable edge can have.
local NEIGHBOUR_ENDS = set({ "dcim.interface", "dcim.frontport", "dcim.rearport" })
local CABLE_ENDS = set({
    "dcim.interface", "dcim.frontport", "dcim.rearport", "dcim.poweroutlet", "dcim.powerport", "dcim.consoleport",
    "dcim.consoleserverport",
})
local CIRCUIT_END = "circuits.circuittermination"
local PREFIX = { coordinate = "", circuitcoordinate = "c", powerpanelcoordinate = "p", powerfeedcoordinate = "f" }

-- The id of the coordinate group asked for, or nil when there is no "default" yet.
local function coordinate_group(group_id: string): number?
    local type = util.type("coordinategroup")
    if group_id == "default" then
        local found = rows(type, { filter = { name = "default" }, fields = { "id" } })[1]
        return found and found.id
    end
    local id = if string.match(group_id, "^%d+$") then tonumber(group_id) else nil
    local found = if id and nbx.can("view", type) then nbx.get(type, id) else nil
    if not found then
        nbx.fail(404, "Invalid coordinate group")
    end
    return id
end

local function coordinates(group: number?)
    local out = {}
    if group then
        for model, prefix in PREFIX do
            for _, row in rows(util.type(model), { filter = { group_id = group }, fields = { "device", "x", "y" } }) do
                if row.device then
                    local key = if prefix == "" then row.device else prefix .. row.device
                    out[key] = { row.x, row.y }
                end
            end
        end
    end
    return out
end

local function place(node, stored, custom)
    node.physics, node.x, node.y = true, 0, 0
    local at = stored[node.id]
    if at then
        node.x, node.y, node.physics = at[1], at[2], false
        return
    end
    -- The older way: a custom field "coordinates" with "X;Y".
    local text = custom and custom.coordinates
    if typeof(text) == "string" then
        local parts = string.split(text, ";")
        local x = parts[1] and string.match(parts[1], "^%s*([+-]?%d+)%s*$")
        local y = parts[2] and string.match(parts[2], "^%s*([+-]?%d+)%s*$")
        if x and y then
            node.x, node.y, node.physics = tonumber(x), tonumber(y), false
        end
    end
end

local function fact(node, label: string, value)
    if value ~= nil and value ~= "" then
        table.insert(node.title, { label, tostring(value) })
    end
end

-- The lines under a node, in the order asked for; what is empty is left out.
local function label(node, wanted, values)
    local lines = {}
    for _, item in wanted do
        local value = values[item]
        if value ~= nil and value ~= "" then
            table.insert(lines, tostring(value))
        end
    end
    node.label, node.label_num_lines, node.shape = table.concat(lines, "\n"), #lines, "image"
end

local function device_node(d, full_name, stored, wanted, image_of)
    local name = d.name or full_name
    local address = d["primary_ip6.address"] or d["primary_ip4.address"]
    local node = { id = d.id, name = name, title = json.array({}), href = nbx.href("dcim.device", d.id) }
    fact(node, "Type", d["device_type.model"])
    fact(node, "Role", d["role.name"])
    fact(node, "Serial", d.serial)
    fact(node, "IP Address", address)
    fact(node, "Site", d["site.name"])
    fact(node, "Location", d["location.name"])
    fact(node, "Rack", d["rack.name"])
    if d.position then
        fact(node, "Position", if d.face and d.face ~= "" then `{d.position} ({d.face})` else d.position)
    end
    for _, pair in { { "site", "site" }, { "location", "location" }, { "rack", "rack" }, { "virtual_chassis", "virtual_chassis" } } do
        local key, field = pair[1], pair[2]
        if d[field .. ".name"] then
            node[key], node[key .. "_id"] = d[field .. ".name"], d[field]
        end
    end
    local colour = d["role.color"]
    if colour and colour ~= "" then
        node["color.border"] = "#" .. colour
    end
    place(node, stored, d.custom_fields)
    label(node, wanted, {
        devicename = name, devicetype = d["device_type.model"], role = d["role.name"], description = d.description,
        primaryipv4 = d["primary_ip4.address"], primaryipv6 = d["primary_ip6.address"], outofbandip = d["oob_ip.address"],
        platform = d["platform.name"], serial = d.serial, tenant = d["tenant.name"], site = d["site.name"],
        location = d["location.name"], rack = d["rack.name"], virtualchassis = d["virtual_chassis.name"], assettag = d.asset_tag,
    })
    node.image, node.glyph, node.icon = image_of("dcim.devicerole", d.role, d["role.slug"])
    return node
end

-- Circuits, power panels and power feeds.
local function other_node(type: string, prefix: string, row, name, facts, values, stored, wanted, image_of)
    local node = { id = prefix .. row.id, name = name, title = json.array({}), href = nbx.href(type, row.id) }
    for _, f in facts do
        fact(node, f[1], f[2])
    end
    place(node, stored, row.custom_fields)
    values.devicename, values.description = name, row.description
    label(node, wanted, values)
    node.image, node.glyph, node.icon = image_of(type, nil, nil)
    return node
end

local LINES = { wireless = { 2, 10, 2, 10 }, power = { 5, 5, 3, 3 }, logical = { 1, 10, 1, 10 } }

-- a and b: {name =, device_name =, device_id =}.
local function edge(edges, wanted, kind: string, a, b, more)
    local cable, provider, href = more.cable, more.provider, more.href
    local out = {
        id = #edges + 1, from = a.device_id, to = b.device_id, color = "#2b7ce9",
        title = {
            kind = kind,
            a = { a.device_name or "device A name unknown", a.name or "device A name unknown" },
            b = { b.device_name or "device B name unknown", b.name or "device B name unknown" },
            provider = provider,
        },
        smooth = not wanted.straight_cables, href = href,
    }
    if kind == "Circuit" then
        out.dashes = true
    elseif kind == "Wireless Connection" then
        out.dashes = LINES.wireless
    elseif kind == "Power Connection" then
        out.dashes = LINES.power
    elseif kind == "Interface Connection" then
        out.dashes, out.width, out.color = LINES.logical, 3, "#f1c232"
    end
    if cable then
        out.href = nbx.href("dcim.cable", cable.id)
        if cable.label and cable.label ~= "" then
            out.title.label = cable.label
            if wanted.draw_cable_labels then
                out.label = cable.label
            end
        end
        if cable.color and cable.color ~= "" then
            out.color = "#" .. cable.color
        end
    end
    if wanted.draw_termination_labels then
        out.drawTerminationLabel, out.cable_a_name, out.cable_b_name = true, out.title.a[2], out.title.b[2]
    end
    table.insert(edges, out)
end

-- An ordered set: what is added first comes first.
local function collect()
    local list, has = {}, {}
    return list, has, function(id)
        if id and not has[id] then
            has[id] = true
            table.insert(list, id)
        end
    end
end

function M.build(filter, wanted)
    local options = { grid_size = wanted.grid_size }
    for _, name in { "group_sites", "group_locations", "group_racks", "group_virtualchassis" } do
        if wanted[name] then
            options[name] = "on"
        end
    end
    local selected = rows("dcim.device", { filter = filter, fields = { "id", "site" }, order = "name" })
    if #selected == 0 then
        return { nodes = json.array({}), edges = json.array({}), options = options, group = wanted.group_id, empty = "no_devices" }
    end

    local device_ids, on_map, sites = {}, {}, {}
    for _, d in selected do
        table.insert(device_ids, d.id)
        on_map[d.id] = true
        if d.site then
            sites[d.site] = true
        end
    end
    local site_ids = util.ids(sites)
    local stored = coordinates(coordinate_group(wanted.group_id))
    local image_of = pictures.resolver()

    -- Cables, their ends (only those the person may see) and the names of the ports.
    local cables, ends_of, ports, asked = {}, {}, {}, {}
    local function load_cables(ids)
        local wanted_ids = {}
        for _, id in ids do
            if not asked[id] then
                asked[id] = true
                table.insert(wanted_ids, id)
            end
        end
        for _, t in rows("dcim.cabletermination", {
            filter = { cable_id = wanted_ids },
            fields = { "id", "cable", "cable_end", "termination_type", "termination_id", "device" },
        }) do
            local list = ends_of[t.cable]
            if not list then
                list = {}
                ends_of[t.cable] = list
            end
            table.insert(list, t)
        end
        for id, row in by_id("dcim.cable", wanted_ids, { "id", "label", "color" }) do
            cables[id] = row
        end
        local new = {} -- type of port -> ids whose names are not read yet
        for _, id in wanted_ids do
            local list = ends_of[id]
            if list then
                table.sort(list, function(a, b)
                    if a.cable_end ~= b.cable_end then
                        return a.cable_end < b.cable_end
                    end
                    return a.id < b.id
                end)
                for _, t in list do
                    if CABLE_ENDS[t.termination_type] then
                        new[t.termination_type] = new[t.termination_type] or {}
                        table.insert(new[t.termination_type], t.termination_id)
                    end
                end
            end
        end
        for type, ids_of_type in new do
            ports[type] = ports[type] or {}
            for id, row in by_id(type, ids_of_type, { "id", "name" }) do
                ports[type][id] = row.name
            end
        end
    end
    local function port_name(type: string, id: number): string?
        return ports[type] and ports[type][id]
    end

    local function cables_at(ids)
        local out = {}
        for _, row in rows("dcim.cable", { filter = { device_id = ids }, fields = { "id" } }) do
            table.insert(out, row.id)
        end
        table.sort(out)
        return out
    end

    -- Complete paths from interfaces of the devices on the map: the interfaces and where each path ends.
    local wireless_links = nil
    local function wireless()
        wireless_links = wireless_links or rows("wireless.wirelesslink", { fields = { "id", "ssid", "interface_a", "interface_b" } })
        return wireless_links
    end
    local INTERFACE_FIELDS = { "id", "name", "device", "cable", "wireless_link" }
    local function paths(ids)
        local starts = {}
        for _, row in rows("dcim.interface", { filter = { device_id = ids, cabled = "true" }, fields = INTERFACE_FIELDS }) do
            starts[row.id] = row
        end
        local linked = {}
        for _, link in wireless() do
            if link.interface_a then
                table.insert(linked, link.interface_a)
            end
            if link.interface_b then
                table.insert(linked, link.interface_b)
            end
        end
        local here = set(ids)
        for id, row in by_id("dcim.interface", linked, INTERFACE_FIELDS) do
            if here[row.device] then
                starts[id] = row
            end
        end
        local order = {}
        for id in starts do
            table.insert(order, id)
        end
        table.sort(order)
        local ends = if #order > 0 and nbx.can("view", "dcim.interface") then nbx.paths("dcim.interface", order) else {}
        local far = {}
        for _, id in order do
            for _, e in ends[id] or {} do
                if e.type == "dcim.interface" then
                    table.insert(far, e.id)
                end
            end
        end
        return order, starts, ends, by_id("dcim.interface", far, INTERFACE_FIELDS)
    end

    local device_cables = cables_at(device_ids)
    load_cables(device_cables)

    if wanted.show_neighbors then
        local origins = {}
        for _, cable in device_cables do
            for _, t in ends_of[cable] or {} do
                if on_map[t.device] and NEIGHBOUR_ENDS[t.termination_type] then
                    origins[cable .. t.cable_end] = cable
                end
            end
        end
        local near = {}
        for _, cable in origins do
            for _, t in ends_of[cable] or {} do
                if t.device and not origins[cable .. t.cable_end] then
                    near[t.device] = true
                end
            end
        end
        if wanted.show_logical_connections then
            local order, _, ends, far = paths(device_ids)
            for _, id in order do
                for _, e in ends[id] or {} do
                    local destination = e.type == "dcim.interface" and far[e.id]
                    if destination and destination.device then
                        near[destination.device] = true
                    end
                end
            end
        end
        local added = {}
        for id in near do
            if not on_map[id] then
                table.insert(added, id)
            end
        end
        table.sort(added)
        for _, row in rows("dcim.device", { filter = { id = added }, fields = { "id" } }) do
            on_map[row.id] = true
            table.insert(device_ids, row.id)
        end
        device_cables = cables_at(device_ids)
        load_cables(device_cables)
    end

    -- Every device node, with its names and facts, read once at the end; here only which ones.
    local devices_drawn, _, draw_device = collect()
    local names = {}
    local function device_name(id: number): string?
        local row = names[id]
        return row and row.name
    end
    for id, row in by_id("dcim.device", device_ids, { "id", "name" }) do
        names[id] = row
    end

    local nodes, edges = json.array({}), json.array({})
    local cable_ends = {} -- cable -> {A = end, B = end}
    local label_items = wanted.node_label_items

    if wanted.show_circuit then
        local known = {}
        for _, row in rows(CIRCUIT_END, { filter = { site_id = site_ids }, fields = { "id", "circuit" } }) do
            if row.circuit then
                known[row.circuit] = true
            end
        end
        local at_devices = {}
        for _, cable in device_cables do
            for _, t in ends_of[cable] or {} do
                if t.termination_type == CIRCUIT_END then
                    table.insert(at_devices, t.termination_id)
                end
            end
        end
        for _, row in by_id(CIRCUIT_END, at_devices, { "id", "circuit" }) do
            if row.circuit then
                known[row.circuit] = true
            end
        end

        local terminations, visible = {}, {}
        for _, t in rows(CIRCUIT_END, {
            filter = { circuit_id = util.ids(known) },
            fields = { "id", "circuit", "term_side", "cable", "cable_end" },
        }) do
            -- A cable the person may not see hides the end.
            if t.circuit and not (t.cable_end and t.cable_end ~= "" and not t.cable) then
                table.insert(terminations, t)
                visible[t.id] = t
            end
        end
        table.sort(terminations, function(a, b)
            if a.circuit ~= b.circuit then
                return a.circuit < b.circuit
            end
            return (a.term_side or "") < (b.term_side or "")
        end)
        local circuit_ids, circuit_cables = {}, {}
        for _, t in terminations do
            circuit_ids[t.circuit] = true
            if t.cable then
                table.insert(circuit_cables, t.cable)
            end
        end
        load_cables(circuit_cables)
        local circuits = by_id("circuits.circuit", util.ids(circuit_ids),
            { "id", "cid", "provider.name", "type.name", "description", "tenant.name", "custom_fields" })

        local drawn, has_circuit, draw_circuit = collect()
        local function circuit_end(t)
            if t.termination_type == CIRCUIT_END then
                local own = visible[t.termination_id]
                local circuit = own and circuits[own.circuit]
                if not circuit then
                    return nil
                end
                return { name = circuit["provider.name"], device_name = circuit.cid, device_id = "c" .. circuit.id, circuit = circuit.id }
            elseif NEIGHBOUR_ENDS[t.termination_type] and on_map[t.device] then
                return { name = port_name(t.termination_type, t.termination_id), device_name = device_name(t.device), device_id = t.device, device = t.device }
            end
            return nil
        end

        local done, links = {}, {}
        for _, t in terminations do
            local circuit = circuits[t.circuit]
            if not circuit then
                continue
            end
            if wanted.show_unconnected then
                draw_circuit(t.circuit)
            end
            if not t.cable or done[t.cable] then
                continue
            end
            local a, b = nil, nil
            for _, e in ends_of[t.cable] or {} do
                if e.cable_end == "A" then
                    a = a or e
                else
                    b = b or e
                end
            end
            if not (a and b) then
                continue
            end
            done[t.cable] = true
            local from, to = circuit_end(a), circuit_end(b)
            if not (from and to) then
                continue
            end
            for _, side in { from, to } do
                if side.device then
                    draw_device(side.device)
                    draw_circuit(t.circuit)
                end
            end
            table.insert(links, { cable = cables[t.cable], provider = circuit["provider.name"], from = from, to = to })
        end
        -- Circuit-to-circuit cables only when both circuits are on the map.
        for _, link in links do
            local a, b = link.from.circuit, link.to.circuit
            if not ((a and not has_circuit[a]) or (b and not has_circuit[b])) then
                edge(edges, wanted, "Circuit", link.from, link.to, { cable = link.cable, provider = link.provider })
            end
        end
        for _, id in drawn do
            local c = circuits[id]
            table.insert(nodes, other_node("circuits.circuit", "c", c, c.cid,
                { { "Provider", c["provider.name"] }, { "Type", c["type.name"] } },
                { tenant = c["tenant.name"] }, stored, label_items, image_of))
        end
    end

    if wanted.show_power then
        local at_devices = set(device_cables)
        local feeds = {}
        for _, f in rows("dcim.powerfeed", {
            fields = {
                "id", "name", "power_panel", "power_panel.name", "power_panel.site", "cable", "cable_end", "type", "supply",
                "phase", "amperage", "voltage", "description", "tenant.name", "rack.name", "custom_fields",
            },
            order = "id",
        }) do
            if f["power_panel.name"] and (sites[f["power_panel.site"]] or (f.cable and at_devices[f.cable])) then
                table.insert(feeds, f)
            end
        end
        local drawn_feeds, panels = {}, {}
        local panel_order, _, draw_panel = collect()
        for _, f in feeds do
            local peer_name = ""
            if not wanted.show_unconnected then
                local peer = nil
                for _, t in (f.cable and ends_of[f.cable]) or {} do
                    if t.termination_type == "dcim.powerport" and on_map[t.device] then
                        peer = t
                    end
                end
                if not peer then
                    continue
                end
                peer_name = port_name(peer.termination_type, peer.termination_id)
            end
            draw_panel(f.power_panel)
            panels[f.power_panel] = true
            table.insert(drawn_feeds, f)
            local a = { name = f["power_panel.name"], device_name = "", device_id = "p" .. f.power_panel }
            local b = { name = f.name, device_name = peer_name, device_id = "f" .. f.id }
            edge(edges, wanted, "Power Connection", a, b, {})
            if f.cable and f.cable_end then
                -- The feed is one end of its cable; the cable step joins it to the device.
                cable_ends[f.cable] = cable_ends[f.cable] or {}
                cable_ends[f.cable][f.cable_end] = b
            end
        end
        for _, f in drawn_feeds do
            table.insert(nodes, other_node("dcim.powerfeed", "f", f, f.name, {
                { "Power Panel", f["power_panel.name"] }, { "Type", f.type }, { "Supply", f.supply }, { "Phase", f.phase },
                { "Amperage", f.amperage }, { "Voltage", f.voltage },
            }, { tenant = f["tenant.name"], rack = f["rack.name"] }, stored, label_items, image_of))
        end
        local found = by_id("dcim.powerpanel", util.ids(panels),
            { "id", "name", "site.name", "location.name", "description", "custom_fields" })
        for _, id in panel_order do
            local p = found[id]
            if p then
                table.insert(nodes, other_node("dcim.powerpanel", "p", p, p.name,
                    { { "Site", p["site.name"] }, { "Location", p["location.name"] } },
                    { site = p["site.name"], location = p["location.name"] }, stored, label_items, image_of))
            end
        end
    end

    if wanted.show_logical_connections then
        local order, starts, ends, far = paths(device_ids)
        local captured = {}
        for _, id in order do
            local start = starts[id]
            for _, e in ends[id] or {} do
                local destination = e.type == "dcim.interface" and far[e.id]
                -- The original remembers only where a connection started: the other direction is skipped.
                if not destination or not on_map[destination.device] or captured[destination.id] then
                    continue
                end
                local same_cable = start.cable ~= nil and start.cable == destination.cable
                local same_link = start.wireless_link ~= nil and start.wireless_link == destination.wireless_link
                if not wanted.show_single_cable_logical_conns and (same_cable and wanted.show_cables or same_link and wanted.show_wireless) then
                    continue
                end
                captured[start.id] = true
                edge(edges, wanted, "Interface Connection",
                    { name = start.name, device_name = device_name(start.device), device_id = start.device },
                    { name = destination.name, device_name = device_name(destination.device), device_id = destination.device },
                    { href = nbx.href("dcim.interface", start.id) .. "trace/" })
                draw_device(start.device)
                draw_device(destination.device)
            end
        end
    end

    if wanted.show_cables then
        local ignored, pairs_done = set(wanted.ignore_cable_type), {}
        for _, cable in device_cables do
            for _, link in ends_of[cable] or {} do
                local type = link.termination_type
                if not (on_map[link.device] and CABLE_ENDS[type]) or ignored[string.sub(type, 6)] then
                    continue
                end
                local side, other = link.cable_end, if link.cable_end == "A" then "B" else "A"
                local at = cable_ends[cable]
                local complete = false
                if not at then
                    at = {}
                    cable_ends[cable] = at
                elseif at[other] then
                    complete = true
                end
                at[side] = link
                if not complete then
                    continue
                end
                local function finish(x)
                    if not x.termination_type then
                        return x -- a power feed
                    end
                    draw_device(x.device)
                    return { name = port_name(x.termination_type, x.termination_id), device_name = device_name(x.device), device_id = x.device }
                end
                local b = finish(at.B)
                local a = finish(at.A)
                local key = `{cable} {a.device_id} {b.device_id}`
                if not pairs_done[key] then
                    pairs_done[key] = true
                    edge(edges, wanted, "Cable", a, b, { cable = cables[cable] })
                end
            end
        end
    end

    if wanted.show_wireless then
        local ids = {}
        for _, link in wireless() do
            if link.interface_a and link.interface_b then
                table.insert(ids, link.interface_a)
                table.insert(ids, link.interface_b)
            end
        end
        local interfaces = by_id("dcim.interface", ids, INTERFACE_FIELDS)
        for _, link in wireless() do
            local a, b = interfaces[link.interface_a], interfaces[link.interface_b]
            if not (a and b and on_map[a.device] and on_map[b.device]) then
                continue
            end
            draw_device(a.device)
            draw_device(b.device)
            edge(edges, wanted, "Wireless Connection",
                { name = a.name, device_name = device_name(a.device), device_id = a.device },
                { name = b.name, device_name = device_name(b.device), device_id = b.device },
                { href = nbx.href("wireless.wirelesslink", link.id) })
        end
    end

    if wanted.show_unconnected then
        for _, d in selected do
            draw_device(d.id)
        end
    end

    local full = by_id("dcim.device", devices_drawn, DEVICE_FIELDS)
    local types = {}
    for _, d in full do
        if not d.name and d.device_type then
            types[d.device_type] = true
        end
    end
    local full_names = by_id("dcim.devicetype", util.ids(types), { "id", "model", "manufacturer.name" })
    for _, id in devices_drawn do
        local d = full[id]
        if d then
            local t = full_names[d.device_type]
            local name = t and string.format("%s %s", t["manufacturer.name"] or "", t.model)
            table.insert(nodes, device_node(d, name, stored, label_items, image_of))
        end
    end

    return { nodes = nodes, edges = edges, group = wanted.group_id, options = options }
end

return M
