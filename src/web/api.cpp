#include "web/api.hpp"

#include <algorithm>
#include <format>
#include <random>

#include "core/serialize.hpp"
#include "dcim/trace.hpp"
#include "web/parts.hpp"
#include "web/view.hpp"

namespace nbx {
namespace {

const std::string not_permitted = "You do not have permission to perform this action on this object.";

std::string arg(const Query::Args& args, string_view name) {
    for (const auto& [k, v] : args)
        if (k == name) return v;
    return "";
}
std::string type_name(const Json& v) {
    return v.is_string() ? "str" : v.is_boolean() ? "bool" : v.is_number_integer() ? "int" : v.is_number() ? "float" : v.is_array() ? "list" : v.is_object() ? "dict" : "NoneType";
}

// [[near ends, cable, far ends], ...]
Json trace_json(Store& store, Serializer& out, const Json& row) {
    Json segments = Json::array();
    const auto hops = stored_hops(store, row);
    for (size_t i = 0; i + 2 < hops.size() && !hops[i].empty(); i += 3) {
        const auto show = [&](size_t n) {
            Json list = Json::array();
            for (const Node& x : hops[n]) list.push_back(out.nested(*x.entry, store.get(*x.entry, x.id)));
            return list;
        };
        Json link;
        if (!hops[i + 1].empty()) {
            const Node& x = hops[i + 1][0];
            link = out.nested(*x.entry, store.get(*x.entry, x.id));
            if (x.entry->key == "dcim.cable") {  // here, a cable is described more fully
                const Json all = out.full(*x.entry, store.get(*x.entry, x.id));
                link = Json::object();
                for (const char* k : {"id", "url", "display_url", "type", "status", "label", "color", "length", "length_unit", "description"}) link[k] = all[k].is_object() ? all[k]["value"] : all[k];
            }
        }
        segments.push_back({show(i), link, show(i + 2)});
    }
    return segments;
}

class Api {
public:
    Api(Store& s, const Peppers& peppers, const ApiRequest& r) : s_(s), r_(r), out_(s, r.base), writer_(s, {s.viewer, new_request_id(), "", r.path, r.method}) {
        writer_.peppers = &peppers;
        for (const auto& [k, v] : r.args) writer_.actor.args[k] = v;
    }

    Reply run() {
        const bool reading = r_.method == "GET" || r_.method == "HEAD";
        if (r_.path == "/api/") {
            Json all = Json::object();
            for (const auto& [key, e] : s_.cat.entries())
                if (!e.api_path.empty() && e.serializer >= 0) all[key] = r_.base + e.api_path;
            return {200, all};
        }
        if (r_.path == "/api/status/") return {200, {{"netbox-version", netbox_version}, {"software", "netbox-cxx"}}};
        const Entry* e = s_.cat.by_api_path(r_.path);
        std::string id;
        bool tracing = false;
        if (!e && r_.path.ends_with('/')) {
            std::string path = r_.path;
            if ((tracing = path.ends_with("/trace/"))) path.resize(path.size() - 6);
            const auto cut = path.find_last_of('/', path.size() - 2);
            e = s_.cat.by_api_path(path.substr(0, cut + 1)), id = path.substr(cut + 1, path.size() - cut - 2);
            if (!all_digits(id)) e = nullptr;
        }
        if (!e || e->serializer < 0) return missing();
        static const std::map<std::string, const char*> actions{{"GET", "view"}, {"HEAD", "view"}, {"POST", "add"}, {"PUT", "change"}, {"PATCH", "change"}, {"DELETE", "delete"}};
        const auto action = actions.find(r_.method);
        const bool fixed = e->key == "core.objectchange" || e->key == "core.objecttype" || e->key == "core.datafile" || e->key == "core.job";
        if (action == actions.end() || (!id.empty() && r_.method == "POST") || ((fixed || tracing) && !reading)) return {405, {{"detail", "Method \"" + r_.method + "\" not allowed."}}};
        if ((!reading && !r_.may_write) || !s_.viewer.can(action->second, *e)) return {403, {{"detail", "You do not have permission to perform this action."}}};
        if (reading) {
            if (id.empty()) return list(*e);
            const Json row = s_.allowed(*e, std::stoll(id));
            if (row.is_null()) return missing(*e);
            if (tracing) return is_path_endpoint(*e) ? Reply{200, trace_json(s_, out_, row)} : missing();
            return show(200, *e, row);
        }
        if (s_.config.flag("MAINTENANCE_MODE")) return {503, {{"detail", maintenance_text}}};
        return write(*e, id);
    }

private:
    static Reply missing() { return {404, {{"detail", "Not found."}}}; }
    static Reply missing(const Entry& e) { return {404, {{"detail", "No " + std::string(e.model->class_name) + " matches the given query."}}}; }

    Reply finish(Reply reply) {  // lets tools/compare_api.py see gaps
        std::string names;
        for (const auto& n : out_.missing()) names += (names.empty() ? "" : ",") + n;
        if (!names.empty()) reply.headers["X-Unported-Fields"] = names;
        return reply;
    }
    Reply show(int status, const Entry& e, const Json& row) {
        Reply reply{status, full(e, row)};
        if (const std::string tag = etag_of(row); !tag.empty()) reply.headers["ETag"] = tag;
        return finish(reply);
    }
    Json full(const Entry& e, const Json& row) {
        Json body = out_.full(e, row);
        if (e.key == "users.token")
            if (const auto made = writer_.token_secrets.find(row["id"]); made != writer_.token_secrets.end()) body["token"] = made->second;
        return body;
    }

    Reply list(const Entry& e) {
        const auto number = [&](const char* name, long fallback) {
            const std::string v = arg(r_.args, name);
            if (v.empty()) return fallback;
            if (!all_digits(v) || v.size() > 9) throw BadRequest(std::string("invalid ") + name);
            return std::stol(v);
        };
        const long most = s_.config.number("MAX_PAGE_SIZE");
        long limit = number("limit", s_.config.number("PAGINATE_COUNT"));
        if (most && (limit == 0 || limit > most)) limit = most;
        const long offset = number("offset", 0);
        Query q = s_.visible(e);
        q.filter(r_.args);
        if (const std::string by = arg(r_.args, "ordering"); !by.empty()) q.order(by);
        const std::int64_t total = q.count(s_.db);
        if (limit == 0) limit = std::max<long>(total, 1);
        const std::string brief = arg(r_.args, "brief");
        Json results = Json::array();
        for (const Json& row : q.rows(s_.db, limit, offset)) results.push_back(brief == "true" || brief == "1" ? out_.nested(e, row) : out_.full(e, row));
        const auto at = [&](long o) {
            std::multimap<std::string, std::string> all{{"limit", std::to_string(limit)}};
            if (o > 0) all.emplace("offset", std::to_string(o));
            for (const auto& [k, v] : r_.args)
                if (k != "limit" && k != "offset") all.emplace(k, v);
            std::string url = r_.base + r_.path;
            for (char mark = '?'; const auto& [k, v] : all) url += mark + url_encode(k) + "=" + url_encode(v), mark = '&';
            return url;
        };
        return finish({200, {{"count", total}, {"next", offset + limit < total ? Json(at(offset + limit)) : Json()}, {"previous", offset > 0 ? Json(at(std::max(0L, offset - limit))) : Json()}, {"results", results}}});
    }

    Reply write(const Entry& e, const std::string& id) {
        Json data;
        if (!r_.body.empty()) {
            try { data = Json::parse(r_.body); } catch (const Json::exception&) { return {400, {{"detail", "JSON parse error - the request body is not valid JSON."}}}; }
        }
        if (id.empty() && r_.method != "POST") return bulk(e, data);
        if (data.is_array() && id.empty()) return bulk_create(e, data);
        if (data.is_null()) data = Json::object();
        if (!data.is_object()) return {400, {{all_fields, {"Invalid data. Expected a dictionary, but got " + type_name(data) + "."}}}};
        writer_.actor.message = message(data);
        Transaction t(s_.db);
        try {
            if (r_.method == "POST") {
                const auto made = writer_.create(e, data);
                writer_.commit(t);
                Reply reply = show(201, e, s_.get(e, made));
                reply.headers["Location"] = r_.base + e.api_path + std::to_string(made) + "/";
                return reply;
            }
            const std::int64_t n = std::stoll(id);
            const Json row = s_.allowed(e, n, r_.method == "DELETE" ? "delete" : "change");
            if (row.is_null()) return missing(e);
            if (!r_.if_match.empty() && r_.if_match != "*")
                if (const std::string tag = etag_of(row); !tag.empty() && !matches(tag)) return {412, {{"detail", "The object has been modified since it was last retrieved."}}, {{"ETag", tag}}};
            if (r_.method == "DELETE") {
                writer_.remove(e, n);
                writer_.commit(t);
                return {204, nullptr};
            }
            writer_.update(e, n, data, r_.method == "PATCH");
            writer_.commit(t);
            return show(200, e, s_.get(e, n));
        } catch (const Rejected& why) {
            s_.forget();
            return {why.status, why.body};
        }
    }
    bool matches(const std::string& tag) const {
        const std::string all = "," + r_.if_match + ",";
        std::string tight;
        std::ranges::copy_if(all, std::back_inserter(tight), [](char c) { return c != ' '; });
        return tight.contains("," + tag + ",");
    }
    static std::string message(const Json& data) { return data.is_object() && data.contains("changelog_message") && data["changelog_message"].is_string() ? data["changelog_message"].get<std::string>() : ""; }

    // --- several objects in one request: all of them or none ---

    struct Failures {
        Json list = Json::array();
        std::set<int> statuses;
        void add(const char* key, const Json& which, const Json& errors, int status) { list.push_back({{key, which}, {"errors", errors}}), statuses.insert(status); }
        int status() const { return statuses.contains(403) ? 403 : statuses.contains(409) ? 409 : 400; }
        Reply reply(size_t total, const char* what, int status) const { return {status, {{"detail", std::format("{} of {} objects {}", list.size(), total, what)}, {"errors", list}}}; }
    };

    template <class F> bool attempt(Failures& failed, const char* key, const Json& which, F&& work) {
        s_.db.query("SAVEPOINT item");
        try {
            work();
            s_.db.query("RELEASE item");
            return true;
        } catch (const Protected& why) {
            failed.add(key, which, {{all_fields, {std::format("Unable to delete: {} dependent object(s) prevent deletion.", why.count)}}}, 409);
        } catch (const Rejected& why) {
            const Json errors = why.status == 403 ? Json{{all_fields, {not_permitted}}} : why.body.size() == 1 && why.body.contains("detail") ? Json{{all_fields, {why.body["detail"]}}} : why.body;
            failed.add(key, which, errors, why.status == 403 ? 403 : 400);
        }
        s_.db.query("ROLLBACK TO item");
        s_.db.query("RELEASE item");
        s_.forget();
        return false;
    }

    void check_all(Failures& failed, const Entry& e, const char* key, const std::vector<std::pair<Json, std::int64_t>>& done, const char* action) {
        for (const auto& [which, id] : done)
            if (s_.allowed(e, id, action).is_null()) failed.add(key, which, {{all_fields, {not_permitted}}}, 403);
        std::ranges::stable_sort(failed.list.get_ref<Json::array_t&>(), {}, [&](const Json& x) { return x[key].template get<std::int64_t>(); });
    }

    Reply bulk_create(const Entry& e, const Json& data) {
        Failures failed;
        std::vector<std::pair<Json, std::int64_t>> made;
        Transaction t(s_.db);
        writer_.defer_check = true;
        for (size_t i = 0; i < data.size(); ++i) {
            if (!data[i].is_object()) {
                failed.add("index", i, {{all_fields, {"Invalid data. Expected a dictionary, but got " + type_name(data[i]) + "."}}}, 400);
                continue;
            }
            attempt(failed, "index", i, [&] {
                writer_.actor.message = message(data[i]);
                made.push_back({i, writer_.create(e, data[i])});
            });
        }
        check_all(failed, e, "index", made, "add");
        if (!failed.list.empty()) { s_.forget(); return failed.reply(data.size(), "could not be created.", failed.status()); }
        writer_.commit(t);
        Json body = Json::array();
        for (const auto& [i, id] : made) body.push_back(full(e, s_.get(e, id)));
        return finish({201, body});
    }

    Reply bulk(const Entry& e, const Json& data) {
        const bool deleting = r_.method == "DELETE";
        if (data.is_null() || data == "" || (data.is_object() && data.empty())) return {400, {{"detail", "Expected a list of objects, but no data was submitted."}}};
        if (!data.is_array()) return {400, {{"detail", "Expected a list of objects, but got " + type_name(data) + "."}}};
        Failures bad, twice, lost, failed;
        std::vector<std::int64_t> ids;
        for (size_t i = 0; i < data.size(); ++i) {
            const Json& x = data[i];
            if (!x.is_object()) bad.add("index", i, {{all_fields, {"Invalid data. Expected a dictionary, but got " + type_name(x) + "."}}}, 400);
            else if (!x.contains("id")) bad.add("index", i, {{"id", {"This field is required."}}}, 400);
            else if (const Json& id = x["id"]; id.is_number_integer()) ids.push_back(id);
            else if (id.is_string() && all_digits(id)) ids.push_back(std::stoll(id.get<std::string>()));
            else bad.add("index", i, {{"id", {id.is_null() ? "This field may not be null." : "A valid integer is required."}}}, 400);
        }
        if (!bad.list.empty()) return bad.reply(data.size(), "failed validation.", 400);
        std::set<std::int64_t> seen;
        for (const auto id : ids)
            if (const auto n = std::ranges::count(ids, id); seen.insert(id).second && n > 1) twice.add("id", id, {{"id", {std::format("Each object may be specified only once; ID {} is listed {} times", id, n)}}}, 400);
        if (!twice.list.empty()) return twice.reply(data.size(), "are listed more than once.", 400);
        Transaction t(s_.db);
        for (const auto id : ids)
            if (s_.allowed(e, id, deleting ? "delete" : "change").is_null()) lost.add("id", id, {{"id", {std::format("Object with ID {} does not exist", id)}}}, 400);
        if (!lost.list.empty()) return lost.reply(data.size(), "could not be found.", 400);

        std::vector<std::pair<Json, std::int64_t>> done;
        writer_.defer_check = true;
        for (size_t i = 0; i < ids.size(); ++i)
            attempt(failed, "id", ids[i], [&] {
                writer_.actor.message = message(data[i]);
                if (deleting) {
                    if (!s_.get(e, ids[i]).is_null()) writer_.remove(e, ids[i]);  // an earlier one may have taken it along
                    return;
                }
                Json fields = data[i];
                fields.erase("id");
                writer_.update(e, ids[i], fields, r_.method == "PATCH");
                done.push_back({ids[i], ids[i]});
            });
        if (!deleting) check_all(failed, e, "id", done, "change");
        if (!failed.list.empty()) { s_.forget(); return failed.reply(ids.size(), deleting ? "could not be deleted." : "could not be updated.", failed.status()); }
        writer_.commit(t);
        if (deleting) return {204, nullptr};
        Json body = Json::array();
        for (const auto id : ids) body.push_back(full(e, s_.get(e, id)));
        return finish({200, body});
    }

    Store& s_;
    const ApiRequest& r_;
    Serializer out_;
    Writer writer_;
};

}  // namespace

std::string new_request_id() {
    std::random_device random;
    std::uint64_t a = (std::uint64_t(random()) << 32) | random(), b = (std::uint64_t(random()) << 32) | random();
    a = (a & ~0xF000ull) | 0x4000ull, b = (b & ~(3ull << 62)) | (2ull << 62);
    return std::format("{:08x}-{:04x}-{:04x}-{:04x}-{:012x}", a >> 32, (a >> 16) & 0xFFFF, a & 0xFFFF, b >> 48, b & 0xFFFFFFFFFFFFull);
}

std::string etag_of(const Json& row) {
    for (const char* c : {"last_updated", "created"})
        if (row.contains(c) && row[c].is_string()) {
            std::string at = row[c];
            if (at.ends_with('Z')) at.pop_back();
            if (at.ends_with(".000000")) at.resize(at.size() - 7);
            return "W/\"" + at + "+00:00\"";
        }
    return "";
}

Reply handle_api(Store& store, const Peppers& peppers, const ApiRequest& request) {
    try {
        ApiCall call{store, request, peppers};
        for (const Part& part : parts())
            if (part.api)
                if (auto reply = part.api(call)) return *reply;
        return Api(store, peppers, request).run();
    } catch (const Rejected& why) {
        store.forget();
        return {why.status, why.body};
    } catch (const BadRequest& why) {
        return {400, {{"detail", why.what()}}};
    } catch (const UnsupportedPath& why) {
        return {501, {{"detail", why.what()}}};
    }
}

Reply provision_token(const Catalog& cat, Db& db, const Peppers& peppers, const ApiRequest& request) {
    Json in = Json::parse(request.body, nullptr, false);
    Json errors = Json::object();
    for (const char* f : {"username", "password"})
        if (!in.is_object() || !in.contains(f) || !in[f].is_string()) errors[f] = {"This field is required."};
    if (!errors.empty()) return {400, errors};
    const Config config = Config::load(db);
    if (config.flag("MAINTENANCE_MODE")) return {503, {{"detail", maintenance_text}}};
    const auto session = sign_in(db, in["username"], in["password"], false);
    if (!session) return {403, {{"detail", "Invalid username/password"}}};
    end_session(db, session->key);
    // Anyone may make tokens for themselves, so this does not go through their permissions.
    Store store(cat, db, User::system(), config);
    ApiRequest make = request;
    for (const char* f : {"username", "password"}) in.erase(f);
    in["user"] = session->user;
    make.path = cat.at("users.token").api_path, make.body = in.dump();
    return handle_api(store, peppers, make);
}

}  // namespace nbx
