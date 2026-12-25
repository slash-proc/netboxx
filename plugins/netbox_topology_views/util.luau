-- Small helpers every part uses.
local M = {}

M.name = "netbox_topology_views"
M.home = "/plugins/netbox_topology_views/"

function M.type(model: string): string
    return M.name .. "." .. model
end

function M.is_true(value): boolean
    return value ~= nil and string.lower(tostring(value)) == "true"
end

-- The first value of a query or form parameter.
function M.first(params, name: string): string?
    local values = params[name]
    return values and values[1]
end

function M.set(list)
    local out = {}
    for _, v in list do
        out[v] = true
    end
    return out
end

function M.ids(set)
    local out = {}
    for id in set do
        table.insert(out, id)
    end
    table.sort(out)
    return json.array(out)
end

-- Objects of a type the person may see: nothing, not an error, when they may not see the type at all or a filter is an empty list.
function M.rows(type: string, options)
    local action = options.action or "view"
    if not nbx.can(action, type) then
        return {}
    end
    for _, value in options.filter or {} do
        if typeof(value) == "table" and #value == 0 then
            return {}
        end
    end
    return nbx.list(type, options)
end

function M.by_id(type: string, ids, fields)
    local out = {}
    for _, row in M.rows(type, { filter = { id = ids }, fields = fields }) do
        out[row.id] = row
    end
    return out
end

function M.encode(text): string
    return (string.gsub(tostring(text), "[^%w%-%._~]", function(c)
        return string.format("%%%02X", string.byte(c))
    end))
end

return M
