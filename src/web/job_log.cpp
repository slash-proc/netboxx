// The Log tab of a job (NetBox's JobLogView): the entries the job wrote while it ran, newest last.
#include "web/parts.hpp"
#include "web/view.hpp"

namespace nbx {
namespace {

Json entries_of(const Json& row) {
    const Json raw = row.value("log_entries", Json::array());
    if (raw.is_array()) return raw;
    Json parsed = raw.is_string() ? Json::parse(raw.get<std::string>(), nullptr, false) : Json();
    return parsed.is_array() ? parsed : Json::array();
}

void on_object(Visit&, const Entry& e, const Json& row, Extras& extra) {
    if (e.key != "core.job") return;
    extra.tabs.push_back({{"label", "Log"}, {"href", href(e, Store::id(e, row)) + "log/"}, {"count", entries_of(row).size()}});
}

bool page(Visit& v) {
    const std::string& p = v.req.path;
    static const std::string tail = "log/";
    if (!p.ends_with("/" + tail)) return false;
    const auto [list, text] = split_id(p.substr(0, p.size() - tail.size()));
    const Entry* e = v.store.cat.by_list_path(list);
    if (!e || e->key != "core.job" || !all_digits(text)) return false;
    if (!v.store.viewer.can("view", *e)) return v.not_allowed(), true;
    const Json row = v.store.allowed(*e, std::stoll(text));
    if (row.is_null()) return v.not_found(), true;
    const std::string here = href(*e, Store::id(*e, row));
    Json rows = Json::array();
    for (const Json& entry : entries_of(row))
        rows.push_back({{"time", entry.value("timestamp", "")}, {"level", entry.value("level", "")}, {"message", entry.value("message", "")}});
    Json tabs = Json::array();
    tabs.push_back({{"label", "Job"}, {"href", here}, {"active", false}});
    tabs.push_back({{"label", "Log"}, {"href", here + "log/"}, {"active", true}});
    v.data["job"] = {{"text", row.value("name", "")}, {"list", e->list_path}, {"href", here}};
    v.data["tabs"] = tabs;
    v.data["entries"] = rows;
    v.show(200, "job_log.html", "Log of " + row.value("name", std::string()));
    return true;
}

}  // namespace

extern const Part job_log_part;
const Part job_log_part{.page = page, .object = on_object};

}  // namespace nbx
