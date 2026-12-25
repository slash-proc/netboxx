// What the REST API offers besides objects: the API root and its apps, status, who is signed in, the user's config and
// the connected-device locator.
#include <algorithm>

#include <cctype>

#include "core/catalog.hpp"
#include "core/preferences.hpp"
#include "core/serialize.hpp"
#include "dcim/trace.hpp"
#include "plugins/plugin.hpp"
#include "web/api.hpp"
#include "web/parts.hpp"

namespace nbx {
namespace {

const std::vector<std::string> apps{"circuits", "core", "dcim", "extras", "ipam", "plugins", "tenancy", "users", "virtualization", "vpn", "wireless"};

const Reply signed_out{403, {{"detail", "Authentication credentials were not provided."}}};
const Reply not_shown{404, {{"detail", "Not found."}}};

// As NetBox's merge of the user's config: dictionaries join, anything else replaces what was there.
Json deep_merge(Json original, const Json& added) {
    for (const auto& [k, v] : added.items()) {
        if (original.contains(k) && original[k].is_object() && v.is_object()) original[k] = deep_merge(original[k], v);
        else original[k] = v;
    }
    return original;
}

// /api/ and /api/<app>/: the places one level down, by name.
std::optional<Reply> roots(ApiCall& c) {
    const std::string& path = c.req.path;
    if (path == "/api/") {
        Json all = Json::object();
        for (const std::string& app : apps) all[app] = c.req.base + "/api/" + app + "/";
        all["status"] = c.req.base + "/api/status/";
        return Reply{200, all};
    }
    if (!path.starts_with("/api/") || !path.ends_with('/') || path.size() < 6) return {};
    const std::string app = path.substr(5, path.size() - 6);
    if (std::ranges::find(apps, app) == apps.end() || app == "plugins") return {};  // /api/plugins/ is in plugins.cpp
    if (!c.reading()) return Reply{405, {{"detail", "Method \"" + c.req.method + "\" not allowed."}}};
    Json all = Json::object();
    const std::string prefix = "/api/" + app + "/";
    for (const auto& [key, e] : c.store.cat.entries()) {
        if (e.serializer < 0 || !e.api_path.starts_with(prefix)) continue;
        const std::string name = e.api_path.substr(prefix.size());
        if (name.find('/') == name.size() - 1) all[name.substr(0, name.size() - 1)] = c.req.base + e.api_path;
    }
    if (app == "dcim") all["connected-device"] = c.req.base + "/api/dcim/connected-device/";
    return Reply{200, all};
}

// What NetBox's status shows that this program knows: no Django, no RQ workers. The plugins: name to version, by name.
Reply status() {
    std::map<std::string, Json> named;
    for (const Plugin& p : plugins()) named[p.name] = p.about("version").empty() ? Json() : Json(p.about("version"));
    Json on = Json::object();
    for (const auto& [name, version] : named) on[name] = version;
    return Reply{200, {{"netbox-version", std::string(netbox_version)}, {"netbox-full-version", std::string(netbox_version)}, {"plugins", on}}};
}

// The user making the request, in the shape of the users API.
std::optional<Reply> who(ApiCall& c) {
    if (c.req.path != "/api/authentication-check/") return {};
    if (!c.reading()) return Reply{405, {{"detail", "Method \"" + c.req.method + "\" not allowed."}}};
    if (c.store.viewer.id == 0) return signed_out;
    const Entry& user = c.store.cat.at("users.user");
    Serializer out(c.store, c.req.base);
    return Reply{200, out.full(user, c.store.get(user, c.store.viewer.id))};
}

std::optional<Reply> config(ApiCall& c) {
    if (c.req.path != "/api/users/config/") return {};
    if (c.store.viewer.id == 0) return signed_out;
    if (c.reading()) return Reply{200, preferences(c.store)};
    if (c.req.method != "PATCH") return Reply{405, {{"detail", "Method \"" + c.req.method + "\" not allowed."}}};
    if (!c.req.may_write) return Reply{403, {{"detail", "You do not have permission to perform this action."}}};
    Json in = parse_json(c.req.body);
    if (in.is_discarded()) return Reply{400, {{"detail", "JSON parse error - the request body is not valid JSON."}}};
    if (!in.is_object()) return Reply{400, {{"detail", "Expected a dictionary of settings."}}};
    const Json data = deep_merge(preferences(c.store), in);
    Transaction t(c.store.db);
    c.store.db.query("INSERT INTO users_userconfig (user_id, data) VALUES (?1, ?2) ON CONFLICT (user_id) DO UPDATE SET data = excluded.data", {c.store.viewer.id, data.dump()});
    t.commit();
    return Reply{200, data};
}

// The device on the far side of a peer's interface, when that is a device.
std::optional<Reply> connected(ApiCall& c) {
    if (c.req.path != "/api/dcim/connected-device/") return {};
    if (!c.reading()) return Reply{405, {{"detail", "Method \"" + c.req.method + "\" not allowed."}}};
    const std::string peer = arg(c.req.args, "peer_device"), port = arg(c.req.args, "peer_interface");
    if (peer.empty() || port.empty()) return Reply{400, {{"detail", "Request must include \"peer_device\" and \"peer_interface\" filters."}}};
    Store& s = c.store;
    Query devices = s.visible(s.cat.at("dcim.device"));
    devices.where("o.name = " + devices.param(peer));
    const auto found = devices.rows(s.db, 1);
    if (found.empty()) return not_shown;
    Query interfaces = s.visible(s.cat.at("dcim.interface"));
    interfaces.where("o.device_id = " + interfaces.param(found[0]["id"]) + " AND o.name = " + interfaces.param(port));
    const auto near = interfaces.rows(s.db, 1);
    if (near.empty()) return not_shown;
    // Like NetBox: the path from that interface must be active and end at an interface.
    const Json path = near[0]["_path_id"].is_null() ? Json() : s.get(s.cat.at("dcim.cablepath"), near[0]["_path_id"]);
    if (path.is_null() || path["is_active"] != 1) return not_shown;
    const auto hops = stored_hops(s, near[0]);
    if (hops.empty() || hops.back().empty() || hops.back()[0].entry->key != "dcim.interface") return not_shown;
    const Entry& device = s.cat.at("dcim.device");
    const Json row = s.allowed(device, s.get(s.cat.at("dcim.interface"), hops.back()[0].id)["device_id"]);
    if (row.is_null()) return not_shown;
    Serializer out(s, c.req.base);
    return Reply{200, out.full(device, row)};
}

std::string lowered(std::string text) {
    std::ranges::transform(text, text.begin(), [](unsigned char ch) { return char(std::tolower(ch)); });
    return text;
}

// /api/extras/custom-field-choice-sets/ID/choices/: the choices of a set, those containing q first, paged.
std::optional<Reply> choices_api(ApiCall& c) {
    const std::string prefix = "/api/extras/custom-field-choice-sets/", suffix = "/choices/";
    const std::string& path = c.req.path;
    if (!path.starts_with(prefix) || !path.ends_with(suffix) || path.size() <= prefix.size() + suffix.size()) return {};
    const std::string id = path.substr(prefix.size(), path.size() - prefix.size() - suffix.size());
    if (!all_digits(id)) return {};
    if (!c.reading()) return Reply{405, {{"detail", "Method \"" + c.req.method + "\" not allowed."}}};
    Store& s = c.store;
    const Entry& sets = s.cat.at("extras.customfieldchoiceset");
    if (!s.viewer.can("view", sets)) return Reply{403, {{"detail", "You do not have permission to perform this action."}}};
    const Json set = s.allowed(sets, std::stoll(id));
    if (set.is_null()) return not_shown;
    const std::string q = lowered(arg(c.req.args, "q"));
    std::vector<Catalog::Choice> found;
    for (const Catalog::Choice& ch : s.cat.choices(set)) {
        const std::string value = ch.value.is_string() ? ch.value.get<std::string>() : ch.value.dump();
        if (q.empty() || lowered(value).contains(q) || lowered(ch.label).contains(q)) found.push_back(ch);
    }
    const Paging page = paging(s, c.req);
    const auto total = std::int64_t(found.size());
    Json results = Json::array();
    for (std::int64_t i = page.offset; i < total && i < page.offset + page.limit_for(total); ++i) results.push_back({{"id", found[size_t(i)].value}, {"display", found[size_t(i)].label}});
    return Reply{200, page.reply(c.req, total, results)};
}

std::optional<Reply> info_api(ApiCall& c) {
    if (auto root = roots(c)) return root;
    if (c.req.path == "/api/status/") return c.reading() ? status() : Reply{405, {{"detail", "Method \"" + c.req.method + "\" not allowed."}}};
    if (auto reply = who(c)) return reply;
    if (auto reply = config(c)) return reply;
    if (auto reply = choices_api(c)) return reply;
    return connected(c);
}

}  // namespace

extern const Part schema_part;
const Part schema_part{.page = nullptr, .api = info_api};

}  // namespace nbx
