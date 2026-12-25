// The REST API described: as OpenAPI for programs, as a page for people. Both come from the catalog, which also runs the API.
#include "core/yaml.hpp"
#include "web/forms.hpp"
#include "web/parts.hpp"
#include "web/scripts_api.hpp"

namespace nbx {
namespace {

Json named(const std::string& name) { return {{"$ref", "#/components/schemas/" + name}}; }
std::string name_of(const Entry& e) { return std::string(e.model->class_name); }
bool offered(const Entry& e) { return !e.api_path.empty() && e.serializer >= 0; }
bool fixed(const Entry& e) { return e.key == "core.objectchange" || e.key == "core.objecttype" || e.key == "core.datafile" || e.key == "core.job"; }

Json object_shape(const Catalog& cat, const Json& fields, bool writing, bool partial);

// The type of one value. "writing": as clients send it, where references are ids and choices plain values.
Json shape(const Catalog& cat, const Json& f, bool writing) {
    const std::string cls = f["class"];
    const auto scalar = [&](const std::string& c) -> Json {
        if (c == "BooleanField") return {{"type", "boolean"}};
        if (c == "IntegerField" || c == "BigIntegerField" || c == "RelatedObjectCountField" || c == "PrimaryKeyRelatedField" || c == "DurationField") return {{"type", "integer"}};
        if (c == "DecimalField") return {{"type", "number"}, {"format", "double"}};
        if (c == "DateTimeField") return {{"type", "string"}, {"format", "date-time"}};
        if (c == "DateField") return {{"type", "string"}, {"format", "date"}};
        if (c == "UUIDField") return {{"type", "string"}, {"format", "uuid"}};
        if (c == "EmailField") return {{"type", "string"}, {"format", "email"}};
        if (c == "URLField" || c.ends_with("HyperlinkedIdentityField")) return {{"type", "string"}, {"format", "uri"}};
        if (c == "ImageField") return {{"type", "string"}, {"format", writing ? "binary" : "uri"}};
        if (c == "JSONField" || c == "CustomFieldsDataField" || c == "AttributesField" || c == "GFKSerializerField" || c == "DictField") return {{"type", "object"}, {"additionalProperties", true}};
        return {{"type", "string"}};
    };
    const Entry* to = f.contains("to") && f["to"].is_string() ? cat.find(f["to"].get<std::string>()) : nullptr;
    Json one;
    if (to && to->nested < 0) one = object_shape(cat, cat.serializer(f["nested"]), writing, false);  // parts that only exist inside others
    else if (to) one = writing ? Json{{"type", "integer"}, {"description", "ID of a " + std::string(to->model->label)}} : named("Brief" + name_of(*to));
    else one = scalar(f.value("many", false) && f.contains("child") ? f["child"].get<std::string>() : cls);
    if (f.contains("choices") && f["choices"].is_array() && cls != "DictField") {
        Json values = Json::array(), labels = Json::array();
        for (const Json& c : f["choices"]) {
            if (c.is_array() && c.size() == 2 && c[1].is_array()) for (const Json& x : c[1]) values.push_back(x[0]), labels.push_back(x[1]);  // in groups
            else if (c.is_array() && c.size() == 2) values.push_back(c[0]), labels.push_back(c[1]);
        }
        const std::string type = !values.empty() && values[0].is_number() ? "integer" : "string";
        if (writing || cls != "ChoiceField") one = {{"type", type}, {"enum", values}};
        else one = {{"type", "object"}, {"properties", {{"value", {{"type", type}, {"enum", values}}}, {"label", {{"type", "string"}, {"enum", labels}}}}}};
    }
    if (one.contains("type")) {
        if (one["type"] == "string") for (const auto& [ours, theirs] : {std::pair{"max_length", "maxLength"}, std::pair{"min_length", "minLength"}}) if (f.contains(ours)) one[theirs] = f[ours];
        if (one["type"] == "integer" || one["type"] == "number") for (const auto& [ours, theirs] : {std::pair{"min_value", "minimum"}, std::pair{"max_value", "maximum"}}) if (f.contains(ours) && !to) one[theirs] = f[ours];
    }
    if (f.value("many", false)) one = {{"type", "array"}, {"items", one}};
    if (f.value("null", false)) {
        if (one.contains("$ref")) one = {{"allOf", {one}}};
        one["nullable"] = true;
    }
    return one;
}

Json object_shape(const Catalog& cat, const Json& fields, bool writing, bool partial) {
    Json properties = Json::object(), required = Json::array();
    for (const Json& f : fields) {
        const bool read_only = f.value("read_only", false);
        if (writing ? read_only : f.value("write_only", false)) continue;
        Json one = shape(cat, f, writing);
        if (read_only && !one.contains("$ref")) one["readOnly"] = true;
        properties[f["name"].get<std::string>()] = one;
        if (writing ? !partial && f.value("required", false) : true) required.push_back(f["name"]);
    }
    Json out{{"type", "object"}, {"properties", properties}};
    if (!required.empty()) out["required"] = required;
    return out;
}

Json filter_shape(const std::string& cls) {
    if (cls == "BooleanFilter") return {{"type", "boolean"}};
    const bool many = cls.contains("Multi") || cls.contains("Multiple") || cls.starts_with("Tag");
    const std::string type = cls.contains("BigNumber") || cls == "NumberFilter" || cls == "MultiValueNumberFilter" || cls == "NumericArrayFilter" ? "integer" : cls.contains("Decimal") ? "number" : "string";
    Json one{{"type", type}};
    if (cls.contains("DateTime")) one["format"] = "date-time";
    else if (cls.contains("DateFilter")) one["format"] = "date";
    else if (cls == "UUIDFilter") one["format"] = "uuid";
    return many ? Json{{"type", "array"}, {"items", one}} : one;
}

Json content(const Json& schema) { return {{"application/json", {{"schema", schema}}}}; }
Json answer(const std::string& text, const Json& schema) { return {{"description", text}, {"content", content(schema)}}; }

// The scripts have a handler of their own (scripts_api.cpp): the operations of each of its routes, with the methods it lists.
void describe_scripts(Json& paths, const Entry& e, const Json& operation_errors) {
    const std::string root(e.api_path), name = name_of(e);
    const auto operation = [&](const std::string& what, const std::string& summary, Json responses) {
        responses.update(operation_errors);
        return Json{{"operationId", "extras_script_" + what}, {"summary", summary}, {"tags", {"extras"}}, {"responses", responses}};
    };
    const Json refused = answer("Refused", named("Error")), missing = answer("Not found", named("Error"));
    const Json module{{"type", "object"}, {"properties", {{"id", {{"type", "integer"}}}, {"display", {{"type", "string"}}}, {"file_path", {{"type", "string"}}}, {"created", {{"type", "string"}, {"format", "date-time"}}}, {"last_updated", {{"type", "string"}, {"format", "date-time"}}}}}};
    const Json run{{"required", true}, {"content", content({{"type", "object"}, {"required", {"commit"}},
                   {"properties", {{"data", {{"type", "object"}, {"additionalProperties", true}}}, {"commit", {{"type", "boolean"}}}, {"schedule_at", {{"type", "string"}, {"format", "date-time"}}}, {"interval", {{"type", "integer"}, {"minimum", 1}}}}}})}};
    const Json file{{"required", true}, {"content", {{"multipart/form-data", {{"schema", {{"type", "object"}, {"required", {"file"}}, {"properties", {{"file", {{"type", "string"}, {"format", "binary"}}}}}}}}}}}};
    const auto with_body = [](Json op, const Json& body) { op["requestBody"] = body; return op; };
    std::array<std::map<std::string_view, Json>, 4> operations;
    operations[script_list] = {{"GET", operation("list", "List scripts", {{"200", answer("A page of scripts", named("Paginated" + name + "List"))}})}};
    operations[script_list]["GET"]["parameters"] = {{{"name", "limit"}, {"in", "query"}, {"schema", {{"type", "integer"}}}}, {{"name", "offset"}, {"in", "query"}, {"schema", {{"type", "integer"}}}}};
    operations[script_one] = {{"GET", operation("retrieve", "Get one script", {{"200", answer("The script", named(name))}, {"404", missing}})},
                              {"POST", with_body(operation("run", "Run a script", {{"200", answer("The script, with the job of this run", named(name))}, {"400", refused}, {"404", missing}}), run)}};
    operations[script_upload] = {{"POST", with_body(operation("upload_create", "Upload a script module", {{"201", answer("Created", module)}, {"400", refused}}), file)}};
    for (const auto& [method, what] : {std::pair{"PUT", "upload_update"}, std::pair{"PATCH", "upload_partial_update"}})
        operations[script_replace][method] = with_body(operation(what, "Replace the file of a script module", {{"200", answer("Replaced", module)}, {"400", refused}, {"404", missing}}), file);
    for (size_t kind = 0; kind < script_routes.size(); ++kind) {
        const ScriptRoute& route = script_routes[kind];
        Json item = Json::object();
        if (route.path.contains("{id}"))
            item["parameters"] = {{{"name", "id"}, {"in", "path"}, {"required", true}, {"schema", {{"type", "string"}}}, {"description", kind == script_one ? "The script's ID, or module.name" : "The module's ID, or its file name"}}};
        for (const std::string_view method : route.methods) {
            std::string lower(method);
            for (char& c : lower) c = char(std::tolower(static_cast<unsigned char>(c)));
            item[lower] = operations[kind].at(method);
        }
        paths[root + std::string(route.path)] = item;
    }
}

Json describe(const Catalog& cat) {
    Json paths = Json::object(), schemas = Json::object();
    schemas["Error"] = {{"type", "object"}, {"description", "Either \"detail\", or the names of fields with what is wrong with each."}, {"additionalProperties", true}, {"properties", {{"detail", {{"type", "string"}}}}}};
    const auto parameter = [](const std::string& name, const std::string& text, Json schema) { return Json{{"name", name}, {"in", "query"}, {"description", text}, {"schema", std::move(schema)}}; };
    for (const auto& [key, e] : cat.entries()) {
        const std::string name = name_of(e);
        if (e.nested >= 0) schemas["Brief" + name] = object_shape(cat, cat.serializer(e.nested), false, false);
        if (!offered(e)) continue;
        const Json& fields = cat.serializer(e.serializer);
        schemas[name] = object_shape(cat, fields, false, false);
        schemas["Paginated" + name + "List"] = {{"type", "object"}, {"required", {"count", "results"}}, {"properties", {{"count", {{"type", "integer"}, {"nullable", true}}}, {"next", {{"type", "string"}, {"format", "uri"}, {"nullable", true}}}, {"previous", {{"type", "string"}, {"format", "uri"}, {"nullable", true}}}, {"results", {{"type", "array"}, {"items", named(name)}}}}}};
        Json query = Json::array();
        query.push_back(parameter("q", "Search", {{"type", "string"}}));
        query.push_back(parameter("limit", "Results per page", {{"type", "integer"}}));
        query.push_back(parameter("offset", "Results to skip", {{"type", "integer"}}));
        query.push_back(parameter("start", "Page by ID instead: from this one on", {{"type", "integer"}}));
        query.push_back(parameter("ordering", "Field to order by; \"-\" before it reverses", {{"type", "string"}}));
        query.push_back(parameter("fields", "Only these fields, separated by commas", {{"type", "string"}}));
        query.push_back(parameter("omit", "All but these fields", {{"type", "string"}}));
        query.push_back(parameter("brief", "The short form", {{"type", "boolean"}}));
        std::set<std::string> known{"q", "limit", "offset", "start", "ordering", "fields", "omit", "brief"};
        if (e.spec->contains("filters"))
            for (const Json& f : (*e.spec)["filters"])
                if (known.insert(f[0].get<std::string>()).second) query.push_back({{"name", f[0]}, {"in", "query"}, {"schema", filter_shape(f[1])}});
        const std::string app = key.substr(0, key.find('.')), many(e.model->label_plural), one(e.model->label), id = app + "_" + key.substr(app.size() + 1);
        const auto operation = [&](const std::string& what, const std::string& summary, Json responses) {
            responses["403"] = answer("Not permitted", named("Error"));
            return Json{{"operationId", id + "_" + what}, {"summary", summary}, {"tags", {app}}, {"responses", responses}};
        };
        if (key == "extras.script") {
            describe_scripts(paths, e, {{"403", answer("Not permitted", named("Error"))}});
            continue;
        }
        const Json refused = answer("Refused", named("Error"));
        Json list{{"get", operation("list", "List " + many, {{"200", answer("A page of " + many, named("Paginated" + name + "List"))}, {"400", refused}})}};
        list["get"]["parameters"] = query;
        Json item{{"parameters", {{{"name", "id"}, {"in", "path"}, {"required", true}, {"schema", {{"type", "integer"}}}}}}};
        item["get"] = operation("retrieve", "Get one " + one, {{"200", answer("The " + one, named(name))}, {"404", answer("Not found", named("Error"))}});
        if (!fixed(e)) {
            schemas[name + "Request"] = object_shape(cat, fields, true, false);
            schemas["Patched" + name + "Request"] = object_shape(cat, fields, true, true);
            const auto with_id = [&](const std::string& of) { return Json{{"allOf", {named(of), {{"type", "object"}, {"required", {"id"}}, {"properties", {{"id", {{"type", "integer"}}}}}}}}}; };
            const auto body = [&](Json schema) { return Json{{"required", true}, {"content", content(schema)}}; };
            const auto either = [&](const Json& x) { return Json{{"oneOf", {x, {{"type", "array"}, {"items", x}}}}}; };
            const Json all{{"type", "array"}, {"items", named(name)}};
            list["post"] = operation("create", "Create one or several " + many, {{"201", answer("Created", either(named(name)))}, {"400", refused}});
            list["post"]["requestBody"] = body(either(named(name + "Request")));
            list["put"] = operation("bulk_update", "Replace several " + many, {{"200", answer("Changed", all)}, {"400", refused}});
            list["put"]["requestBody"] = body({{"type", "array"}, {"items", with_id(name + "Request")}});
            list["patch"] = operation("bulk_partial_update", "Change several " + many, {{"200", answer("Changed", all)}, {"400", refused}});
            list["patch"]["requestBody"] = body({{"type", "array"}, {"items", with_id("Patched" + name + "Request")}});
            list["delete"] = operation("bulk_destroy", "Delete several " + many, {{"204", {{"description", "Deleted"}}}, {"409", answer("Others depend on one of them", named("Error"))}});
            list["delete"]["requestBody"] = body({{"type", "array"}, {"items", {{"type", "object"}, {"required", {"id"}}, {"properties", {{"id", {{"type", "integer"}}}}}}}});
            item["put"] = operation("update", "Replace one " + one, {{"200", answer("Changed", named(name))}, {"400", refused}});
            item["put"]["requestBody"] = body(named(name + "Request"));
            item["patch"] = operation("partial_update", "Change one " + one, {{"200", answer("Changed", named(name))}, {"400", refused}});
            item["patch"]["requestBody"] = body(named("Patched" + name + "Request"));
            item["delete"] = operation("destroy", "Delete one " + one, {{"204", {{"description", "Deleted"}}}, {"409", answer("Others depend on it", named("Error"))}});
        }
        paths[e.api_path] = list, paths[e.api_path + "{id}/"] = item;
    }
    return {{"openapi", "3.0.3"}, {"info", {{"title", "NetBox REST API"}, {"version", netbox_version}, {"license", {{"name", "Apache v2 License"}}}}}, {"servers", {{{"url", ""}}}}, {"security", {{{"token", Json::array()}}}}, {"paths", paths},
            {"components", {{"schemas", schemas}, {"securitySchemes", {{"token", {{"type", "apiKey"}, {"in", "header"}, {"name", "Authorization"}, {"description", "Bearer nbt_KEY.TOKEN"}}}}}}}};
}

// What OPTIONS tells about one field, in the words of Django REST framework, which clients such as pynetbox read.
Json field_info(const Catalog& cat, const Json& f) {
    static const std::map<std::string, const char*, std::less<>> words{
        {"BooleanField", "boolean"}, {"CharField", "string"}, {"UUIDField", "string"}, {"URLField", "url"}, {"EmailField", "email"}, {"SlugField", "slug"}, {"IntegerField", "integer"}, {"BigIntegerField", "integer"},
        {"DecimalField", "decimal"}, {"DateField", "date"}, {"DateTimeField", "datetime"}, {"PlainChoiceField", "choice"}, {"ImageField", "image upload"}, {"ListField", "list"}, {"PortMappingsField", "list"}, {"DictField", "nested object"}};
    const std::string cls = f["class"], name = f["name"];
    const auto word = words.find(cls);
    std::string label = name;
    std::ranges::replace(label, '_', ' ');
    const bool read_only = f.value("read_only", false), many_related = cls == "ManyRelatedField";
    Json out{{"type", word != words.end() ? word->second : f.contains("nested") && !many_related ? "nested object" : "field"}, {"required", f.value("required", false)}, {"read_only", read_only}, {"label", capital(label)}};
    for (const char* limit : {"min_length", "max_length", "min_value", "max_value"}) if (f.contains(limit)) out[limit] = f[limit];
    if (read_only) return out;
    Json choices = Json::array();
    if (f.contains("choices") && f["choices"].is_array())
        for (const Json& c : f["choices"]) {
            if (!c.is_array() || c.size() != 2) continue;
            if (c[1].is_array()) for (const Json& x : c[1]) choices.push_back({{"value", x[0]}, {"display_name", x[1]}});
            else choices.push_back({{"value", c[0]}, {"display_name", c[1]}});
        }
    if (f.contains("types") && f["types"].is_array())
        for (const Json& t : f["types"]) if (const Entry* e = t.is_string() ? cat.find(t.get<std::string>()) : nullptr) choices.push_back({{"value", t}, {"display_name", e->model->label}});
    if (cls == "ContentTypeField" && !f.contains("types")) for (const auto& [key, e] : cat.entries()) choices.push_back({{"value", key}, {"display_name", e.model->label}});  // any type
    if (!choices.empty()) out["choices"] = choices;
    return out;
}

// OPTIONS on a list or an object: what may be written there, and the values each field takes.
std::optional<Reply> options(ApiCall& c) {
    const Catalog& cat = c.store.cat;
    const Entry* e = cat.by_api_path(c.req.path);
    std::string id;
    if (!e) {
        std::string list;
        std::tie(list, id) = split_id(c.req.path);
        e = cat.by_api_path(list);
        if (!all_digits(id)) return {};
    }
    if (!e || !offered(*e)) return {};
    Json fields = Json::object(), actions = Json::object();
    for (const Json& f : cat.serializer(e->serializer)) fields[f["name"].get<std::string>()] = field_info(cat, f);
    if (!fixed(*e) && c.req.may_write) {
        if (id.empty() && c.store.viewer.can("add", *e)) actions["POST"] = fields;
        if (c.store.viewer.can("change", *e) && (id.empty() || !c.store.allowed(*e, std::stoll(id), "change").is_null())) actions["PUT"] = fields;
    }
    Json out{{"name", capital(e->model->label) + (id.empty() ? " List" : "")}, {"description", ""}, {"renders", {"application/json"}}, {"parses", {"application/json", "multipart/form-data"}}};
    if (!actions.empty()) out["actions"] = actions;
    return Reply{200, out, {{"Allow", fixed(*e) ? "GET, HEAD, OPTIONS" : id.empty() ? "GET, POST, PUT, PATCH, DELETE, HEAD, OPTIONS" : "GET, PUT, PATCH, DELETE, HEAD, OPTIONS"}}};
}

std::optional<Reply> api(ApiCall& c) {
    const std::string& path = c.req.path;
    if (c.req.method == "OPTIONS" && path != "/api/schema/") return options(c);
    if (path == "/api/schema/swagger-ui/" || path == "/api/schema/redoc/" || path == "/api/docs/") return Reply{302, nullptr, {{"Location", "/core/api/"}}, "text/plain", ""};
    if (path != "/api/schema/") return {};
    if (!c.reading()) return Reply{405, {{"detail", "Method \"" + c.req.method + "\" not allowed."}}};
    bool json = c.req.accept.contains("json");
    for (const auto& [k, v] : c.req.args) if (k == "format") json = v == "json";
    static const std::string text = describe(c.store.cat).dump();  // the same for everyone, for as long as the program runs
    if (json) return Reply{200, nullptr, {}, "application/vnd.oai.openapi+json", text};
    static const std::string yaml = to_yaml(Json::parse(text));
    return Reply{200, nullptr, {{"Content-Disposition", "inline; filename=\"NetBox REST API (" + std::string(netbox_version) + ").yaml\""}}, "application/vnd.oai.openapi", yaml};
}

// --- For people ---

std::string words(const Catalog& cat, const Json& f) {
    if (f.contains("to") && f["to"].is_string()) if (const Entry* to = cat.find(f["to"].get<std::string>())) return (f.value("many", false) ? "list of " + std::string(to->model->label_plural) : std::string(to->model->label)) + (to->nested < 0 ? "" : " (ID)");
    Json s = shape(cat, f, true);
    const bool many = s.value("type", "") == "array";
    if (many) s = s["items"];
    std::string out = many ? "list of " : "";
    if (s.contains("enum")) {
        size_t n = 0;
        for (const Json& x : s["enum"]) {
            if (++n > 12) { out += ", …"; break; }
            out += (n > 1 ? ", " : "") + (x.is_string() ? x.get<std::string>() : x.dump());
        }
        return out;
    }
    const std::string format = s.value("format", ""), type = s.value("type", "");
    out += !format.empty() && format != "double" ? format : type == "string" ? "text" : type == "object" ? "JSON" : type == "integer" ? "whole number" : type == "boolean" ? "true or false" : type;
    if (s.contains("maxLength")) out += ", up to " + s["maxLength"].dump();
    return out;
}

bool page(Visit& v) {
    if (v.req.path != "/core/api/" || v.posted) return false;
    const Catalog& cat = v.store.cat;
    if (const std::string key = v.arg("type"); !key.empty()) {
        const Entry* e = cat.find(key);
        if (!e || !offered(*e)) return v.not_found(), true;
        Json fields = Json::array(), filters = Json::array();
        for (const Json& f : cat.serializer(e->serializer)) fields.push_back({{"name", f["name"]}, {"type", words(cat, f)}, {"required", f.value("required", false) && !f.value("read_only", false)}, {"read_only", f.value("read_only", false)}});
        std::set<std::string> seen;
        if (e->spec->contains("filters"))
            for (const Json& f : (*e->spec)["filters"]) if (const std::string n = f[0]; !n.contains("__") && seen.insert(n).second) filters.push_back(n);
        v.data["fields"] = fields, v.data["filters"] = filters, v.data["path"] = e->api_path, v.data["run"] = key == "extras.script", v.data["fixed"] = fixed(*e) || key == "extras.script";
        return v.render(200, "_api_type.html"), true;
    }
    Json apps = Json::array();
    std::string app;
    for (const auto& [key, e] : cat.entries()) {
        if (!offered(e)) continue;
        if (const std::string of = key.substr(0, key.find('.')); of != app) app = of, apps.push_back({{"name", app}, {"types", Json::array()}});
        apps.back()["types"].push_back({{"key", key}, {"path", e.api_path}, {"label", capital(e.model->label_plural)}});
    }
    v.data["apps"] = apps;
    v.show(200, "api.html", "API");
    return true;
}

}  // namespace

extern const Part openapi_part;
const Part openapi_part{.page = page, .api = api};

}  // namespace nbx
