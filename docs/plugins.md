# Plugins

A plugin is a folder that adds object types, pages, API addresses, panels and tabs, and rules on saving. It is written in YAML, [Luau](https://luau.org) and templates. NetBox's own Python plugins do not run here.

## Switch one on

Put the folder in `<database>.plugins/NAME/`, name it in the settings file and restart:

```ini
plugins = warranty, netbox_topology_views
plugin_netbox_topology_views_allow_coordinates_saving = on
```

- A name is small letters, digits and `_`, and starts with a letter.
- A plugin that comes with the program, such as `netbox_topology_views`, needs no folder of its own.
- Lines that start with `plugin_` are read from the settings file only.
- The server does not start when a named plugin is missing or its `plugin.yaml` is wrong.
- Administrators find the plugins that are on under Plugins in the Admin menu (`/plugins/`), with what each may use and its last mistake. The API lists them at `/api/plugins/installed-plugins/`.

The Luau code of a plugin reaches only what `plugin.yaml` names, with the rights of the person who asks. Its scripts for the browser are not held to that list: they can do whatever the signed-in person can. Install only plugins you trust.

## An example

A warranty for each device, in three files below `netbox.sqlite.plugins/warranty/`.

`plugin.yaml`:

```yaml
name: warranty
title: Warranty
version: 1.0.0
may:
  view: [dcim.device]
models:
  warranty:                       # the type warranty.warranty
    label: warranty
    label_plural: warranties
    path: warranties
    display: "{device} until {ends}"
    order: [-ends]
    fields:
      device:   {type: link, to: dcim.device, required: true, on_delete: cascade}
      starts:   {type: date}
      ends:     {type: date, required: true}
      provider: {type: text, max: 100}
    columns: [device, provider, starts, ends]
menu:
  - label: Warranty
    groups:
      - label: Warranty
        items:
          - {label: Warranties, model: warranty}
```

`main.luau`:

```lua
-- The panel on a device's page.
nbx.panel("dcim.device", {needs = {"warranty.view_warranty"}}, function(req, device)
    local rows = nbx.list("warranty.warranty", {filter = {device_id = device.id}, order = "-ends"})
    local today = os.date("!%Y-%m-%d")
    for _, row in rows do
        row.href = nbx.href("warranty.warranty", row.id)
        row.over = row.ends < today
    end
    return {template = "panel.html", data = {rows = rows}}
end)

-- Runs for every save: form, API or import.
nbx.before_save("warranty.warranty", function(new, old)
    if new.starts and new.ends < new.starts then
        nbx.refuse("A warranty cannot end before it starts.", "ends")
    end
end)
```

`templates/panel.html`:

```html
<section class="card">
  <h2>Warranty</h2>
  {% if length(data.rows) == 0 %}<p class="empty">None recorded.</p>{% endif %}
  <dl>{% for row in data.rows %}<div><dt><a href="{{ row.href }}">{% if row.over %}Ended{% else %}Ends{% endif %} {{ row.ends }}</a></dt><dd>{{ row.provider }}</dd></div>{% endfor %}</dl>
</section>
```

Add `plugins = warranty` to `netbox.sqlite.conf` and restart. There is now a Warranty menu with a list and forms, a panel on each device page, and `/api/plugins/warranty/warranties/`.

## The folder

| | |
|---|---|
| `plugin.yaml` | What it is: types, menu, settings, and what it may use |
| `main.luau` | What it does. Other `.luau` files of the folder are loaded with `require("./name")` |
| `templates/` | Pages |
| `static/` | Style sheets, scripts, pictures, fonts and JSON, served below `/plugins/NAME/static/` |

Changes to `.luau` files and templates show at once. Changes to `plugin.yaml` need a restart.

## plugin.yaml

```yaml
name: shop                      # the folder's name
title: Shop
version: 1.0.0
settings: {open: false}         # name and default; the default decides the kind
may:                            # types of others it uses: view, add, change, delete
  view: [dcim.device, dcim.site]
models:
  item:                         # becomes the type shop.item, table shop_item
    label: item
    label_plural: items
    path: items                 # /plugins/shop/items/ and /api/plugins/shop/items/
    api: items                  # only when the API uses another word
    display: "{name}"           # how an object is called; {field} puts in a value
    order: [name]               # -name for backwards
    unique: [[device, name]]    # together
    fields:
      name:   {type: text, max: 100, required: true, unique: true}
      kind:   {type: choice, choices: {big: Big, small: Small}, default: small}
      count:  {type: integer, min: 0, max: 100, help: How many there are}
      device: {type: link, to: dcim.device, required: true, on_delete: cascade}
      sites:  {type: links, to: dcim.site}
    columns: [name, kind, device]     # of the list, as first shown
    search: {name: 100}               # for the global search; smaller comes first
    private: false                    # true: only the plugin's code reaches it
menu:
  - label: Shop
    groups:
      - label: Goods
        items:
          - {label: Overview, page: overview/, needs: [dcim.view_device]}
          - {label: Items, model: item}
```

`author`, `author_email`, `description` and `license` may be given too. An unknown key is an error.

- The name of a type is small letters and digits. A type of a plugin is its name, a dot and this: `shop.item`.
- Field types: `text` (with `max`; without it, a long text), `slug`, `integer`, `decimal`, `boolean`, `date`, `datetime`, `choice`, `json`, `link`, `links`.
- Every field takes `label`, `help` and `required`. All but `links` take `unique` (not `boolean`, `json` or long text); all but `link` and `links` take `default`. `min` and `max` bound numbers.
- A `link` or `links` field names its type under `to`. `on_delete` of a `link` is `cascade`, `protect` or `clear`; left out, it is `protect` when required, else `clear`.
- Names the program already uses, such as `id`, `tags`, `url` or `path`, are refused.
- Every type also has id, created, last updated, tags, custom fields, journal and change log. It gets a table, list, filters, detail page, forms, bulk actions, import, export, REST API and permissions. It is in the global search only with `search`.
- A private type has no pages, API, tags, custom fields or journal.

A field can be added later; a required one needs a default. A field cannot be removed or changed to another kind: the server then does not start. Switching a plugin off keeps its tables and data, and its `protect` links then block nothing.

## main.luau

Every call starts afresh: the file runs from the top, which registers what the plugin offers, and then the one function that is needed is called. So nothing stays in variables from one call to the next. Keep the top of the file light. Objects can only be read and changed inside the functions. What must last belongs in a type.

```lua
nbx.page("overview/", {title = "Overview", needs = {"dcim.view_device"}, scripts = {"map.js"}, styles = {"map.css"}}, function(req)
    -- req.method, req.path, req.query (name -> list of texts), req.form (the same, of a POST), req.user
    return {template = "overview.html", data = {devices = nbx.count("dcim.device")}}
end)

nbx.api("PATCH", "stock/", function(req)       -- /api/plugins/shop/stock/; req.body is the JSON sent
    return {status = 200, json = {ok = true}}
end)

nbx.tab("dcim.device", {label = "Shop", path = "shop"}, function(req, device)   -- /dcim/devices/5/shop/
    return {template = "tab.html", data = {}}
end)

nbx.panel("dcim.device", {place = "top"}, function(req, device)   -- "top" or "bottom" (the usual); nil shows nothing
    return {template = "panel.html", data = {}}
end)

nbx.before_save("shop.item", function(new, old)     -- old is nil for a new object; change new to change what is saved
    if (new.count or 0) > 10 and new.kind == "small" then nbx.refuse("Too many small ones", "count") end
end)
nbx.after_save("shop.item", function(new, old) end)
nbx.before_delete("shop.item", function(old) end)
```

- `nbx.api` takes `GET`, `POST`, `PUT`, `PATCH` or `DELETE`.
- `needs` lists permissions, such as `dcim.view_device`; without them the page, tab or panel is not there for the person.
- `nbx.tab`, `nbx.panel` and the three functions on saving and deleting work only for types the plugin owns or lists under `may view`. A `before_save` that changes a field also needs `may change`.
- A function on an object gets it as `nbx.get` does, with the same names and values: a link is the id, a list of links a list of ids, custom fields are in `custom_fields`. A new object has no `id` or `display` yet.
- `before_save` changes `new` with values as `nbx.update` takes them; `id` and `display` cannot be changed. Custom fields are changed one by one: `new.custom_fields.code = "x"`, and `nil` empties one.
- Functions on saving and deleting run for changes in the web UI, the API and custom scripts, with the rights of the person who makes the change.

A page or tab function returns one of `{template=, data=, title=}`, `{json=}`, `{redirect=}` (a path of this site) or `{file=, type=, name=}` (a download). A panel returns `{template=, data=}`. An API function returns `json`, `redirect` or `file`. `status` is optional.

## Objects

```lua
nbx.get("dcim.device", 5)                       -- a table, or nil when it does not exist or the person may not see it
nbx.count("dcim.device", {site_id = 3})
nbx.list("dcim.device", {
    filter = {site_id = {3, 4}, status = "active"},    -- the filters of the REST API
    fields = {"id", "name", "site.name", "role.color"},   -- names of fields; a dot follows a link
    order = "name", limit = 100, offset = 0,
    action = "view",                                   -- only objects for which the person may do this
})
local id = nbx.create("shop.item", {name = "a", device = 5})   -- input as the REST API takes it
nbx.update("shop.item", id, {count = 3})             -- only these fields
nbx.delete("shop.item", id)
nbx.paths("dcim.interface", {11, 12})   -- where complete cable paths end: {[11] = {{type = "dcim.interface", id = 40}}}
```

- Everything happens with the rights of the person who asks, and only for types the plugin owns or names under `may`.
- Accounts, groups, permissions, tokens, webhooks and everything under `core` (data sources, jobs, change log, configuration) are for no plugin, except `core.objecttype`. Fields that hold keys and passwords are left out.
- Only a request that sends data can create, update or delete; a GET cannot.
- All changes of one call are saved together when the function ends, or not at all when it fails.
- An unknown filter, or a choice or linked id that does not exist, is an error. An empty list in a filter matches nothing.
- Without `limit` all rows come, up to 50,000; more is an error, never a silent cut.
- In `fields`, a link by itself gives its id (`"site"`), `"site.name"` a value of the linked object, `"site.display"` its name. The key is exactly that text: `row["site.name"]`.
- A number, date or link that is not set is not in the table at all. An empty text is `""`.
- `custom_fields` holds those that are set, by name; a custom field that links to objects holds the id, or a list of ids.
- Following a link needs `may view` on its type, and gives only what the person may see.
- `dcim.cabletermination` (the ends of cables: `cable`, `cable_end`, `termination_type`, `termination_id`, `device`) gives only ends whose cable and port the person may see.
- `nbx.paths` gives only ends the person may see.

A private type needs no permission: the plugin's code decides who sees and changes it, for example by filtering on `nbx.user.id`. No other plugin reaches it. Writing it needs a signed-in user.

## The rest

| | |
|---|---|
| `nbx.setting(name)` | A setting of this plugin |
| `nbx.user` | `id`, `name`, `superuser`; id is 0 when nobody is signed in |
| `nbx.can(action, type)` | Whether the person may do this at all |
| `nbx.href(type, id)` | Address of an object's page, or nil |
| `nbx.refuse(text, field?)` | Ends the call: the change is not made, and the text is shown (status 400) |
| `nbx.fail(status, text)` | Ends the call with a status from 400 to 599 |
| `nbx.now()` | Time as the API writes it |
| `nbx.log(text)`, `print` | A line in the server's log |
| `nbx.static(name)` | The content of a file in the plugin's `static/` folder, or nil; at most 1 MB |
| `json.encode`, `json.decode` | An empty table is `{}`; `json.array(t)` marks a list, also an empty one; `json.null` |

The usual Luau libraries are there, and of `os` only `time`, `date`, `clock` and `difftime`. There is no `table.foreach` or `foreachi`, and a pattern with a `[set]` is refused when the text's length times the pattern's is above 200 million. There is no access to files (beyond `static/`), programs or the network.

## Limits

- A page, API call, tab or panel has 5 seconds; a function on saving or deleting has 1. Each has 128 MB.
- A `.luau` file is at most 1 MB.
- Changes that set each other off are stopped after five levels.
- A mistake ends that call only, and nothing it changed is kept. The log has the line. Administrators also see it on the page; others are told that the plugin has a mistake.

## Templates

Templates use the same language as the program's (Jinja as far as [Inja](https://github.com/pantor/inja) goes). Values are always escaped. A template is only the content; heading, menu and frame come from the program.

```html
<div class="card">{{ data.devices }} devices</div>
<div id="map" data-src="{{ plugin.api }}map/"></div>
```

`data` is what the function returned. `plugin` has `name`, `title`, `href`, `api` and `static`. A name that is not there is a mistake; ask with `existsIn(row, "starts")`.

Scripts and styles are files in `static/`, named in the options of `nbx.page`, `nbx.tab` or `nbx.panel`. Scripts written into a template do not run. Requests that change something send the header `X-CSRFToken` with the page's token: `document.querySelector('meta[name=csrf]').content`.
