// Changing, importing and exporting many objects at once.
#include <fstream>
#include <regex>

#include "core/ip.hpp"
#include "core/preferences.hpp"
#include "dcim/trace.hpp"
#include "extras/sync.hpp"
#include "web/forms.hpp"
#include "web/many.hpp"
#include "web/parts.hpp"

#include "plugins/describe.hpp"

namespace nbx {

extern const Part bulk_part;
namespace {

// Bulk requests carry the ticked ids as pk, or _all with the list's filter; the rest of the arguments are that filter.
const std::vector<std::string> not_filters{"csrf", "pk", "_all", "confirm", "changelog_message", "page", "sort", "per_page", "embed", "exclude", "export"};

}  // namespace
Query::Args list_filter(Visit& v) {
    Query::Args filter;
    for (const auto& [k, x] : v.args())
        if (!std::ranges::contains(not_filters, k)) filter.push_back({k, x});
    return filter;
}
namespace {

// The objects a bulk action is about, as the person may act on them: allowed, and the ones they may not.
std::pair<Ids, Ids> selection(Visit& v, const Entry& e, std::string_view action) {
    Ids ids, denied;
    if (v.arg("_all") == "1") {
        Query q = v.store.visible(e, action);
        q.filter(list_filter(v));
        for (const Json& r : q.select(v.store.db, "o.id")) ids.push_back(r["id"].get<std::int64_t>());
    } else {
        for (const auto& [k, x] : v.args()) {
            if (k != "pk") continue;
            if (!all_digits(x)) throw BadRequest("Each selected object needs a number.");
            ids.push_back(std::stoll(x));
        }
    }
    if (ids.size() > 5000) throw BadRequest("Select at most 5000 objects at a time.");
    Ids allowed;
    for (const std::int64_t id : ids) (v.store.allowed(e, id, action).is_null() ? denied : allowed).push_back(id);
    return {allowed, denied};
}

}  // namespace
Ids chosen_ids(Visit& v, const Entry& e, std::string_view action) { return selection(v, e, action).first; }

// The message of a refusal, without the JSON around it.
std::string why_text(const Rejected& why) {
    if (why.body.is_object() && why.body.contains("detail") && why.body["detail"].is_string()) return why.body["detail"].get<std::string>();
    return why.what();
}

namespace {

// The objects a confirmation page shows, as ids to send along with its form: never the filter, which may match more by then.
Json pk_fields(const Ids& ids, const Ids& denied) {
    Json out = Json::array();
    for (const std::int64_t id : ids) out.push_back({{"name", "pk"}, {"value", std::to_string(id)}});
    for (const std::int64_t id : denied) out.push_back({{"name", "pk"}, {"value", std::to_string(id)}});
    return out;
}

// NetBox's replacement text is Python's: \1 is a group, and a dollar sign is plain.
std::string format_of(const std::string& replace) {
    std::string out;
    for (size_t i = 0; i < replace.size(); ++i) {
        if (replace[i] == '\\' && i + 1 < replace.size() && std::isdigit(static_cast<unsigned char>(replace[i + 1]))) out += '$', out += replace[++i];
        else if (replace[i] == '$') out += "$$";
        else out += replace[i];
    }
    return out;
}

// The text of one table cell, as a CSV export writes it.
std::string cell_text(const Json& cell) {
    if (cell["kind"] != "list") return cell.value("text", "");
    std::string out;
    for (const Json& item : cell["items"]) out += (out.empty() ? "" : ", ") + cell_text(item);
    return out;
}

// Quoted the way Python's csv module quotes, so it reads back the same.
std::string csv_field(const std::string& text, char delimiter) {
    if (text.find_first_of(std::string("\"\r\n") + delimiter) == std::string::npos) return text;
    std::string out = "\"";
    for (const char c : text) out += c == '"' ? "\"\"" : std::string(1, c);
    return out + "\"";
}

// Every row of the list, as the table shows it (its columns, filter and sort), as CSV.
bool export_page(Visit& v) {
    const Entry* e = v.store.cat.by_list_path(v.req.path);
    if (!e || !v.req.has_param("export")) return false;
    const std::string kind = v.arg("export");
    if (kind != "table") return false;  // ?export (all fields) is the export part; an export template: the render part
    if (!v.store.viewer.can("view", *e)) return v.not_allowed(), true;
    try {
        const std::string pref = preference(v.store, "csv_delimiter", Json("comma")).get<std::string>();
        const char delimiter = pref == "semicolon" ? ';' : pref == "pipe" ? '|' : pref == "tab" ? '\t' : ',';
        Query::Args args;
        for (const auto& [k, x] : v.args())
            if (!std::ranges::contains(std::vector<std::string>{"export", "page", "per_page", "embed"}, k)) args.push_back({k, x});
        std::string text;
        Json head;
        for (int page = 1, pages = 1; page <= pages; ++page) {
            Query::Args paged = args;
            paged.push_back({"per_page", "1000"}), paged.push_back({"page", std::to_string(page)});
            const Json table = v.view.table(*e, paged, false);
            pages = table["pages"].get<int>();
            if (page == 1) {
                head = table["head"];
                for (const Json& h : head) text += (text.empty() ? "" : std::string(1, delimiter)) + csv_field(h["label"].get<std::string>(), delimiter);
                text += "\r\n";
            }
            for (const Json& row : table["rows"]) {
                std::string line;
                for (const Json& cell : row["cells"]) line += (line.empty() ? "" : std::string(1, delimiter)) + csv_field(cell_text(cell), delimiter);
                text += line + "\r\n";
            }
        }
        std::string name = "netbox_" + std::string(e->model->label_plural) + ".csv";
        for (char& c : name) if (c == ' ') c = '_';
        v.send(text, "text/csv; charset=utf-8", name);
    } catch (const BadRequest& why) {
        v.message(400, "Bad request", why.what());
    }
    return true;
}

// What NetBox's bulk edit form of each model offers (spec/bulk.json), read once.
const Json& bulk_spec(const std::string& root) {
    static const Json all = [&] {
        std::ifstream in(root + "/spec/bulk.json");
        if (!in) throw std::runtime_error("cannot read spec/bulk.json");
        Json spec = Json::parse(in);
        add_plugin_bulk(spec);
        return spec;
    }();
    return all;
}

// The edit form's fields that bulk edit offers, as the edit form shows them: blank means unchanged.
bool bulk_offered(const Visit& v, const Entry& e) { return editable(e) && bulk_spec(v.root).contains(e.key); }

// A field of the edit form as bulk edit shows it: empty, whatever a new object would start with, unless it was just given.
Json untouched(Json item, const std::vector<std::string>& given) {
    item["required"] = false, item["slug_from"] = "", item["empty"] = true;
    if (item["kind"] == "check") item["kind"] = "select", item["options"] = {{{"value", "on"}, {"label", "Yes"}, {"on", false}}, {{"value", "off"}, {"label", "No"}, {"on", false}}};
    if (given.empty()) {
        item["value"] = "";
        if (item["picker"].is_object()) item["picker"]["chosen"] = Json::array(), item["picker"]["value"] = "";
    }
    for (Json& o : item["options"]) o["on"] = std::ranges::contains(given, o["value"].get<std::string>());
    return item;
}
std::vector<std::string> given_to(Visit& v, const std::string& name) {
    std::vector<std::string> out;
    for (const auto& [k, x] : v.args()) if (k == name && !x.empty() && !std::ranges::contains(out, x)) out.push_back(x);
    return out;
}
// The names a field posts.
std::vector<std::string> names_of(const Json& item) {
    std::vector<std::string> out{item["name"]};
    if (item.contains("type_name")) out.push_back(item["type_name"]);
    if (item["picker"].is_object()) out.push_back(item["picker"]["name"]);
    return out;
}
// Relations to add or to remove (tags, tagged VLANs, groups): the form's own picker for the field, with another name.
Json relation_item(Visit& v, const Entry& e, const std::string& field, const std::string& name, const std::string& label) {
    Query::Args as_field;
    for (const std::string& x : given_to(v, name)) as_field.push_back({field, x});
    const Json page = form_page(v.store, e, nullptr, as_field, Json());
    for (const Json& section : page["sections"])
        for (Json item : section["items"])
            if (item["name"] == field && item["picker"].is_object()) {
                item = untouched(item, given_to(v, name));
                item["name"] = name, item["label"] = label, item["id"] = "f-" + name, item["nullable"] = false;
                item["picker"]["name"] = name, item["picker"]["label"] = label, item["picker"]["id"] = "f-" + name;
                return item;
            }
    return Json();
}

// A mask or prefix length: a number, as the original's field (it sets the prefix length of the address or prefix).
Json length_item(const std::string& name, const std::string& label) {
    return {{"name", name}, {"id", "f-" + name}, {"label", label}, {"help", ""}, {"required", false}, {"error", ""}, {"kind", "number"}, {"value", ""},
            {"options", Json::array()}, {"wide", false}, {"rows", 3}, {"empty", true}, {"list", ""}, {"picker", nullptr}, {"mappings", Json::array()},
            {"slug_from", ""}, {"backend", ""}, {"markdown", false}, {"describe", ""}, {"nullable", false}};
}

// Adds and removes of a relation: the ids the row ends with, set as the field itself (checked and logged as a single edit).
void relation_change(Visit& v, const Entry& e, const Json& row, Json& input, const std::string& field) {
    const auto add = given_to(v, "add_" + field), take = given_to(v, "remove_" + field);
    if (add.empty() && take.empty()) return;
    for (const auto* list : {&add, &take}) for (const std::string& t : *list) if (!all_digits(t) || t.size() > 18) throw BadRequest("Each " + field + " needs a number.");
    Json ids = Json::array(), before = Json::array();
    if (const auto now = v.store.related(e, row, field)) for (const Json& t : now->rows) before.push_back(t["id"]);
    for (const Json& t : before) if (!std::ranges::contains(take, t.dump())) ids.push_back(t);
    const Field* f = find_field(*e.model, field);
    const auto relation = std::ranges::find(e.model->many_to_many, field, &ManyToMany::name);
    const std::string_view target = f ? f->target : relation != e.model->many_to_many.end() ? relation->target : std::string_view();
    const Entry* to = v.store.cat.find(field == "tags" ? std::string_view("extras.tag") : field == "tagged_vlans" ? std::string_view("ipam.vlan") : target);
    for (const std::string& t : add) if (const Json id = std::stoll(t); std::ranges::find(ids, id) == ids.end()) {
        if (to && v.store.allowed(*to, id).is_null() && !v.store.get(*to, id).is_null()) throw BadRequest("Select a valid choice.");
        ids.push_back(id);
    }
    if (ids != before) input[field] = ids;
}

// A new mask or prefix length: the address or prefix keeps its own address and gets the length.
void length_change(Visit& v, const Json& row, Json& input, const std::string& name, const std::string& field) {
    const auto given = given_to(v, name);
    if (given.empty() || !row.contains(field)) return;
    if (!all_digits(given[0]) || given[0].size() > 3) throw BadRequest("A length needs a number.");
    const std::string text = ip_text(row[field], true);
    input[field] = text.substr(0, text.find('/')) + "/" + given[0];
}

// Bulk edit: the same fields as the edit form, each blank unless given; a Clear box empties a field.
// Applied object by object as partial changes, all or none.
bool edit_page(Visit& v) {
    const auto [base, last] = split_id(v.req.path);
    const Entry* e = v.store.cat.by_list_path(base);
    if (!e || last != "edit") return false;
    if (!bulk_offered(v, *e)) return v.message(404, "Not available", "This type of object cannot be bulk edited yet."), true;
    if (!v.store.viewer.can("change", *e)) return v.not_allowed(), true;
    if (!v.posted) return v.go(e->list_path), true;
    try {
        const auto [ids, denied] = selection(v, *e, "change");
        if (ids.empty() && denied.empty()) return v.go(e->list_path), true;
        std::set<std::string> wanted, yes_or_no;
        const Json& spec = bulk_spec(v.root).at(e->key);
        const auto offered = [&](const Json& item) { const std::string name = item["name"]; return item["kind"] != "file" && item["kind"] != "password" && item["kind"] != "mappings" && (spec["fields"].contains(name) || name.starts_with("cf_")); };
        for (const Json& section : form_page(v.store, *e, nullptr, {}, Json())["sections"])
            for (const Json& item : section["items"])
                if (offered(item)) {
                    for (const std::string& name : names_of(item)) wanted.insert(name);
                    if (item["kind"] == "check") yes_or_no.insert(item["name"].get<std::string>());
                }
        Query::Args changes;  // what was given; a Clear box empties its field, whatever else was typed there
        std::set<std::string> cleared;
        for (const auto& [k, x] : v.args())
            if (k.starts_with("clear_") && wanted.contains(k.substr(6))) cleared.insert(k.substr(6));
        for (const auto& [k, x] : v.args()) {
            if (k == "changelog_message") changes.push_back({k, x});
            else if (cleared.contains(k)) continue;
            else if (wanted.contains(k) && !x.empty()) changes.push_back({k, x == "off" && yes_or_no.contains(k) ? "" : x});
        }
        for (const std::string& name : cleared) changes.push_back({name, ""});
        std::set<std::string> relations{"tags"};  // tags, and every relation with an add and a remove field
        for (const auto& [k, x] : spec["fields"].items())
            if (k.starts_with("add_") || k.starts_with("remove_")) relations.insert(k.substr(k.starts_with("add_") ? 4 : 7));
        std::string error;
        if (v.req.has_param("apply") && !ids.empty()) {
            Transaction t(v.store.db);
            try {
                Writer w = v.writer();
                for (const std::int64_t id : ids) {
                    v.store.forget();
                    const Json row = v.store.allowed(*e, id, "change");
                    if (row.is_null()) continue;
                    try {
                        Json input = form_input(v.store, *e, row, changes);
                        for (const std::string& field : relations) relation_change(v, *e, row, input, field);
                        length_change(v, row, input, "mask_length", "address");
                        length_change(v, row, input, "prefix_length", "prefix");
                        if (!input.empty()) w.update(*e, id, input, true);
                    } catch (const Rejected& why) {
                        throw Rejected(why.status, {{"detail", v.store.display(*e, row) + ": " + why_text(why)}});
                    }
                }
                w.commit(t);
                return v.go(e->list_path), true;
            } catch (const Rejected& why) {
                v.store.forget();
                error = why_text(why);
            }
        }
        // The edit form, with only the fields bulk edit offers.
        Json page = form_page(v.store, *e, nullptr, v.req.has_param("apply") ? changes : Query::Args(), Json());
        Json sections = Json::array();
        for (Json section : page["sections"]) {
            Json items = Json::array();
            for (Json item : section["items"])
                if (item["name"] == "tags") {
                    for (const auto& [name, label] : {std::pair{"add_tags", "Add tags"}, std::pair{"remove_tags", "Remove tags"}})
                        if (Json tags = relation_item(v, *e, "tags", name, label); !tags.is_null()) items.push_back(tags);
                } else if (const std::string length = item["name"] == "address" ? "mask_length" : item["name"] == "prefix" ? "prefix_length" : ""; !length.empty() && spec["fields"].contains(length)) {  // not offered itself: its length is
                    items.push_back(length_item(length, spec["fields"][length].value("label", length)));
                } else if (!offered(item)) {  // a relation without a field of its own here: only its add and remove fields
                    for (const char* prefix : {"add_", "remove_"})
                        if (const std::string name = prefix + item["name"].get<std::string>(); spec["fields"].contains(name))
                            if (Json rel = relation_item(v, *e, item["name"], name, spec["fields"][name].value("label", name)); !rel.is_null()) items.push_back(rel);
                } else if (offered(item)) {
                    const bool required = item["required"];
                    std::vector<std::string> given;
                    for (const std::string& name : names_of(item)) for (const std::string& x : given_to(v, name)) given.push_back(x);
                    item = untouched(item, v.req.has_param("apply") ? given : std::vector<std::string>());
                    item["nullable"] = item["name"].get<std::string>().starts_with("cf_") ? !required : std::ranges::any_of(spec["nullable"], [&](const Json& n) { return n == item["name"]; });
                    items.push_back(item);
                    for (const char* prefix : {"add_", "remove_"})  // the relation's own add and remove fields, after it
                        if (const std::string name = prefix + item["name"].get<std::string>(); spec["fields"].contains(name))
                            if (Json rel = relation_item(v, *e, item["name"], name, spec["fields"][name].value("label", name)); !rel.is_null()) items.push_back(rel);
                }
            if (!items.empty()) section["items"] = items, sections.push_back(section);
        }
        v.data["sections"] = sections, v.data["hidden"] = pk_fields(ids, denied), v.data["error"] = error, v.data["count"] = ids.size() + denied.size();
        v.data["plural"] = capital(e->model->label_plural), v.data["list"] = e->list_path, v.data["action"] = e->list_path + "edit/";
        v.data["logged"] = e->spec->contains("features") && std::ranges::contains((*e->spec)["features"], Json("change_logging"));
        v.show(error.empty() ? 200 : 409, "bulk_edit.html", "Edit " + capital(e->model->label_plural));
    } catch (const BadRequest& why) {
        v.message(400, "Bad request", why.what());
    }
    return true;
}

}  // namespace

Json bulk_actions(Visit& v, const Entry& e) {
    Json actions = Json::array();
    if (v.store.viewer.can("change", e) && find_field(*e.model, "name")) actions.push_back({{"label", "Rename"}, {"href", e.list_path + "rename/"}, {"danger", false}});
    if (bulk_offered(v, e) && v.store.viewer.can("change", e)) actions.push_back({{"label", "Edit"}, {"href", e.list_path + "edit/"}, {"danger", false}});
    if (is_cabled(e) && v.store.viewer.can("change", e) && v.store.viewer.can("delete", v.store.cat.at("dcim.cable"))) actions.push_back({{"label", "Disconnect"}, {"href", e.list_path + "disconnect/"}, {"danger", false}});
    if (e.key == "dcim.device" || e.key == "virtualization.virtualmachine") actions.push_back({{"label", "Add components"}, {"href", e.list_path + "add-components/"}, {"danger", false}});
    if (synced_type(e) && v.store.viewer.can("sync", e)) actions.push_back({{"label", "Sync"}, {"href", e.list_path + "sync/"}, {"danger", false}});
    if (v.store.viewer.can("delete", e)) actions.push_back({{"label", "Delete"}, {"href", e.list_path + "delete/"}, {"danger", true}});
    return actions;
}

namespace {

// Tick boxes for the rows of a list, and the bar under the table. Not in embedded tables.
void list(Visit& v, const Entry& e, Extras& extra) {
    if (!v.store.viewer.can("view", e)) return;
    if (v.data["table"].is_object()) v.data["table"]["selectable"] = true;
    v.data["bulk_actions"] = bulk_actions(v, e), v.data["bulk_filter"] = "", v.data["bulk_page_only"] = false;
    extra.bottom.push_back(v.text("_bulk.html", v.data));
}

// Delete the selected objects after one page that shows what goes along with each; nothing goes if any is refused.
bool remove_page(Visit& v) {
    const auto [base, last] = split_id(v.req.path);
    const Entry* e = v.store.cat.by_list_path(base);
    if (!e || last != "delete") return false;
    if (!v.store.viewer.can("delete", *e)) return v.not_allowed(), true;
    if (!v.posted) return v.go(e->list_path), true;
    try {
        const auto [ids, denied] = selection(v, *e, "delete");
        Json rows = Json::array();
        size_t refused = denied.size();
        for (const std::int64_t id : ids) {
            Json d = delete_page(v.store, *e, v.store.allowed(*e, id, "delete"));
            refused += d["refusal"] != "";
            rows.push_back(d);
        }
        for (const std::int64_t id : denied) rows.push_back({{"title", "#" + std::to_string(id)}, {"refusal", "Not found, or you may not delete it."}, {"cancel", ""}, {"groups", Json::array()}, {"total", 0}});
        if (ids.empty() && denied.empty()) return v.go(e->list_path), true;
        std::string error;
        if (v.req.has_param("confirm") && refused == 0) {
            Transaction t(v.store.db);
            try {
                Writer w = v.writer();
                for (const std::int64_t id : ids) {
                    v.store.forget();  // one taken along by an earlier removal is gone, and not an error
                    if (v.store.allowed(*e, id, "delete").is_null()) continue;
                    w.remove(*e, id);
                }
                w.commit(t);
                return v.go(e->list_path), true;
            } catch (const Rejected& why) {
                v.store.forget();
                error = why_text(why);
            }
        }
        // The page's own objects, as ids: confirming deletes exactly these, even if the filter would now match more.
        v.data["rows"] = rows, v.data["refused"] = refused, v.data["hidden"] = pk_fields(ids, denied), v.data["error"] = error;
        v.data["count"] = rows.size(), v.data["plural"] = capital(e->model->label_plural), v.data["list"] = e->list_path, v.data["action"] = e->list_path + "delete/";
        v.data["logged"] = e->spec->contains("features") && std::ranges::contains((*e->spec)["features"], Json("change_logging"));
        v.show(refused || !error.empty() ? 409 : 200, "bulk_delete.html", "Delete " + capital(e->model->label_plural));
    } catch (const BadRequest& why) {
        v.message(400, "Bad request", why.what());
    }
    return true;
}

// Find and replace in names: a preview of the old and new names, then the change, all or nothing.
bool rename_page(Visit& v) {
    const auto [base, last] = split_id(v.req.path);
    const Entry* e = v.store.cat.by_list_path(base);
    if (!e || last != "rename") return false;
    if (!v.store.viewer.can("change", *e) || !find_field(*e->model, "name")) return v.not_allowed(), true;
    if (!v.posted) return v.go(e->list_path), true;
    try {
        const auto [ids, denied] = selection(v, *e, "change");
        const std::string find = v.arg("find"), replace = v.arg("replace");
        const bool regex = v.req.has_param("use_regex");
        std::string error;
        if (find.size() > 200 || replace.size() > 200) throw BadRequest("Find and replace are at most 200 characters each.");
        std::optional<std::regex> pattern;
        if (regex && !find.empty()) {
            try {
                pattern = compile_regex(find);  // the kind that takes no exponential time
            } catch (const std::regex_error&) {
                error = "Invalid regular expression.";
            }
        }
        const bool preview = !find.empty() && error.empty();
        Json rows = Json::array();
        size_t changed = 0;
        if (preview)
            for (const std::int64_t id : ids) {
                const Json row = v.store.allowed(*e, id, "change");
                const std::string old = row["name"].is_string() ? row["name"].get<std::string>() : "";
                std::string now = old;
                if (!regex) {
                    for (size_t at = 0; !find.empty() && (at = now.find(find, at)) != std::string::npos; at += replace.size())
                        now.replace(at, find.size(), replace);
                } else now = std::regex_replace(old, *pattern, format_of(replace));
                changed += now != old;
                rows.push_back({{"id", id}, {"old", old}, {"new", now}, {"changed", now != old}});
            }
        if (v.req.has_param("apply") && preview && error.empty()) {
            Transaction t(v.store.db);
            try {
                Writer w = v.writer();
                for (const Json& r : rows)
                    if (r["changed"] == true) w.update(*e, r["id"], {{"name", r["new"]}}, true);
                w.commit(t);
                return v.go(e->list_path), true;
            } catch (const Rejected& why) {
                v.store.forget();
                error = why_text(why);
            }
        }
        v.data["rows"] = rows, v.data["changed"] = changed, v.data["preview"] = preview && error.empty(), v.data["hidden"] = pk_fields(ids, denied);
        v.data["find"] = find, v.data["replace"] = replace, v.data["regex"] = regex, v.data["error"] = error, v.data["denied"] = denied.size();
        v.data["count"] = ids.size(), v.data["plural"] = capital(e->model->label_plural), v.data["action"] = e->list_path + "rename/", v.data["list"] = e->list_path;
        v.data["logged"] = e->spec->contains("features") && std::ranges::contains((*e->spec)["features"], Json("change_logging"));
        v.show(error.empty() ? 200 : 409, "bulk_rename.html", "Rename " + capital(e->model->label_plural));
    } catch (const BadRequest& why) {
        v.message(400, "Bad request", why.what());
    }
    return true;
}

// Removes the cables of the selected ports; the ports stay. Ports without a cable are passed over, as NetBox does.
bool disconnect_page(Visit& v) {
    const auto [base, last] = split_id(v.req.path);
    const Entry* e = v.store.cat.by_list_path(base);
    if (!e || last != "disconnect" || !is_cabled(*e)) return false;
    const Entry& cable = v.store.cat.at("dcim.cable");
    if (!v.store.viewer.can("change", *e) || !v.store.viewer.can("delete", cable)) return v.not_allowed(), true;
    if (!v.posted) return v.go(e->list_path), true;
    try {
        const auto [ids, denied] = selection(v, *e, "change");
        Json rows = Json::array();
        for (const std::int64_t id : ids) {
            const Json row = v.store.allowed(*e, id, "change");
            if (row["cable_id"].is_null()) continue;
            const Json c = v.store.get(cable, row["cable_id"]);
            rows.push_back({{"title", v.store.display(*e, row)}, {"href", href(*e, id)}, {"cable", v.store.display(cable, c)}});
        }
        if (ids.empty() && denied.empty()) return v.go(e->list_path), true;
        std::string error;
        if (v.req.has_param("confirm")) {
            Transaction t(v.store.db);
            try {
                Writer w = v.writer();
                for (const std::int64_t id : ids) {
                    v.store.forget();  // two ends of one cable: the second finds it gone
                    const Json row = v.store.allowed(*e, id, "change");
                    if (row["cable_id"].is_null() || v.store.allowed(cable, row["cable_id"], "delete").is_null()) continue;
                    w.remove(cable, row["cable_id"]);
                }
                w.commit(t);
                return v.go(e->list_path), true;
            } catch (const Rejected& why) {
                v.store.forget();
                error = why_text(why);
            }
        }
        v.data["rows"] = rows, v.data["hidden"] = pk_fields(ids, denied), v.data["error"] = error, v.data["denied"] = denied.size();
        v.data["list"] = e->list_path, v.data["action"] = e->list_path + "disconnect/", v.data["plural"] = capital(e->model->label_plural);
        v.show(error.empty() ? 200 : 409, "bulk_disconnect.html", "Disconnect " + capital(e->model->label_plural));
    } catch (const BadRequest& why) {
        v.message(400, "Bad request", why.what());
    }
    return true;
}

bool page(Visit& v) { return remove_page(v) || rename_page(v) || disconnect_page(v) || edit_page(v) || export_page(v); }

}  // namespace

const Part bulk_part{.page = page, .list = list};

}  // namespace nbx
