-- The map as a file for draw.io (diagrams.net), after export_data_to_xml of the original.
local icons = require("./icons")

local M = {}

local B64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"
local function base64(text: string): string
    local out = {}
    for i = 1, #text, 3 do
        local a, b, c = string.byte(text, i, i + 2)
        local n = a * 65536 + (b or 0) * 256 + (c or 0)
        local function at(shift)
            local d = bit32.band(bit32.rshift(n, shift), 63) + 1
            return string.sub(B64, d, d)
        end
        table.insert(out, at(18) .. at(12) .. (if b then at(6) else "=") .. (if c then at(0) else "="))
    end
    return table.concat(out)
end

local ESCAPES = { ["&"] = "&amp;", ["<"] = "&lt;", [">"] = "&gt;", ['"'] = "&quot;", ["\n"] = "&#xa;", ["\r"] = "&#xd;", ["\t"] = "&#x9;" }
local function escape(value): string
    -- XML allows no other control characters.
    local text = string.gsub(tostring(value), "[%z\1-\8\11\12\14-\31]", "")
    return (string.gsub(text, '[&<>"\n\r\t]', ESCAPES))
end

local function element(tag: string, attributes, inside: string?): string
    local parts = { "<" .. tag }
    for _, a in attributes do
        table.insert(parts, ` {a[1]}="{escape(a[2])}"`)
    end
    table.insert(parts, if inside then ">" .. inside .. "</" .. tag .. ">" else "/>")
    return table.concat(parts)
end

local KIND_COLOURS = { c = "#0b7c9e", p = "#a86800", f = "#c93472" }

-- The node's tile as on the page: the role's colour and the icon.
local function tile(node): string
    local colour = node["color.border"] or KIND_COLOURS[string.sub(tostring(node.id), 1, 1)] or "#6a4ce2"
    if not string.match(colour, "^#%x%x%x%x%x%x$") then
        colour = "#6a4ce2"
    end
    local function channel(at)
        local v = tonumber(string.sub(colour, at, at + 1), 16) / 255
        return if v <= 0.03928 then v / 12.92 else ((v + 0.055) / 1.055) ^ 2.4
    end
    local light = 0.2126 * channel(2) + 0.7152 * channel(4) + 0.0722 * channel(6) > 0.3
    local ink = if light then "#100e16" else "#ffffff"
    local drawing = string.gsub(icons[node.icon] or icons.unknown, "#fff", ink)
    return `<svg xmlns="http://www.w3.org/2000/svg" width="96" height="96" viewBox="0 0 48 48"><rect width="48" height="48" rx="12" fill="{colour}"/><g transform="translate(8 8) scale(1.333)" fill="none" stroke="{ink}" stroke-width="1.6" stroke-linecap="round" stroke-linejoin="round">{drawing}</g></svg>`
end

local DASHES = {
    ["2,10,2,10"] = "dashed=1;dashPattern=3 6;", ["5,5,3,3"] = "dashed=1;dashPattern=6 6;",
    ["1,10,1,10"] = "dashed=1;dashPattern=1 4;strokeWidth=2;",
}

-- A picture given to a role goes into the file as it is, as in the original; else the tile. Each file is read once.
local function image_of(node, read): string
    if node.glyph == false then
        local name = string.match(node.image, "/static/(.+)$")
        if name then
            if read[name] == nil then
                local content = nbx.static(name)
                read[name] = if content then base64(content) else false
            end
            if read[name] then
                return read[name]
            end
        end
    end
    return base64(tile(node))
end

local function geometry(attributes): string
    table.insert(attributes, { "as", "geometry" })
    return element("mxGeometry", attributes)
end

function M.xml(data): string
    local cells = { element("mxCell", { { "id", "0" } }), element("mxCell", { { "id", "1" }, { "parent", "0" } }) }
    for _, e in data.edges do
        local dashes = if typeof(e.dashes) == "table" then DASHES[table.concat(e.dashes, ",")] or "" else ""
        local colour = if string.match(e.color, "^#%x+$") then e.color else "#2b7ce9"
        table.insert(cells, element("mxCell", {
            { "id", "edge_" .. e.id },
            { "style", "rounded=0;orthogonalLoop=1;jettySize=auto;html=1;endArrow=none;endFill=0;strokeColor=" .. colour .. ";" .. dashes },
            { "edge", "1" }, { "parent", "1" }, { "source", "node_" .. e.from }, { "target", "node_" .. e.to },
        }, geometry({ { "relative", "1" } })))
    end

    -- Nodes without a stored place are set out in rows below, with the original's hint (the original leaves them all at 0;0).
    local nx, ny = 0, 1000
    local read = {}
    for _, node in data.nodes do
        local x, y = node.x, node.y
        if node.physics then
            if nx > 2500 then
                nx, ny = 100, ny + 100
            else
                nx += 100
            end
            x, y = nx, ny
        end
        -- The label is text for the reader, not HTML, although draw.io takes it as HTML when the style says so.
        table.insert(cells, element("mxCell", {
            { "id", "node_" .. node.id }, { "value", node.label or "" },
            { "style", "shape=image;verticalLabelPosition=bottom;verticalAlign=top;imageAspect=0;aspect=fixed;image=data:image/svg+xml," .. image_of(node, read) .. ";perimeter=ellipsePerimeter;fontSize=10;strokeWidth=1;fontColor=#000000;" },
            { "vertex", "1" }, { "parent", "1" },
        }, geometry({ { "x", x }, { "y", y }, { "width", "50" }, { "height", "50" } })))
    end
    if nx > 0 then
        table.insert(cells, element("mxCell", {
            { "id", "noPositionWarning" },
            { "value", "One or more icons are misplaced. This happens if no coordinates are stored for a device. Turn on coordinates saving and make sure to drag all icons in the topology to a specific position before exporting to XML." },
            { "style", "text;html=1;strokeColor=none;fillColor=none;align=center;verticalAlign=middle;whiteSpace=wrap;rounded=0;fontColor=#FF0000;fontStyle=0;fontSize=35;labelBackgroundColor=#FFFF99;labelBorderColor=none;strokeWidth=20;" },
            { "vertex", "1" }, { "parent", "1" },
        }, geometry({ { "x", "0" }, { "y", "0" }, { "width", "870" }, { "height", "100" } })))
    end

    local model = {
        { "dx", "0" }, { "dy", "0" }, { "grid", "0" }, { "guides", "1" }, { "tooltips", "1" }, { "connect", "1" },
        { "arrows", "1" }, { "fold", "1" }, { "page", "1" }, { "pageScale", "1" }, { "pageWidth", "827" },
        { "pageHeight", "1169" }, { "background", "none" }, { "math", "0" }, { "shadow", "0" },
    }
    return '<?xml version="1.0" encoding="UTF-8"?>' .. element("mxfile", { { "host", "app.diagrams.net" }, { "type", "device" } },
        element("diagram", { { "name", "topology" }, { "id", "someid" } },
            element("mxGraphModel", model, element("root", {}, table.concat(cells)))))
end

return M
