#include "web/api.hpp"

#include <algorithm>
#include <format>
#include <random>

#include "core/ldap_sign_in.hpp"
#include "core/serialize.hpp"
#include "dcim/trace.hpp"
#include "web/media.hpp"
#include "web/parts.hpp"
#include "web/view.hpp"

namespace nbx {

std::string type_name(const Json& v) {
    return v.is_string() ? "str" : v.is_boolean() ? "bool" : v.is_number_integer() ? "int" : v.is_number() ? "float" : v.is_array() ? "list" : v.is_object() ? "dict" : "NoneType";
}

namespace {

const std::string not_permitted = "You do not have permission to perform this action on this object.";

// "a,b" -> {"a", "b"}
std::set<std::string> names_in(const std::string& list) {
    std::set<std::string> out;
    std::string name;
    for (const char c : list + ",") {
        if (c != ',') name += c;
        else if (!name.empty()) out.insert(std::exchange(name, {}));
    }
    return out;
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
        choose();
        const Entry* e = s_.cat.by_api_path(r_.path);
        std::string id;
        bool tracing = false, pathing = false;
        if (!e && r_.path.ends_with('/')) {
            std::string path = r_.path;
            if ((tracing = path.ends_with("/trace/"))) path.resize(path.size() - 6);
            else if ((pathing = path.ends_with("/paths/"))) path.resize(path.size() - 6);
            const auto cut = path.find_last_of('/', path.size() - 2);
            e = s_.cat.by_api_path(path.substr(0, cut + 1)), id = path.substr(cut + 1, path.size() - cut - 2);
            if (!all_digits(id)) e = nullptr;
        }
        if (!e || e->serializer < 0) return missing();
        static const std::map<std::string, const char*> actions{{"GET", "view"}, {"HEAD", "view"}, {"POST", "add"}, {"PUT", "change"}, {"PATCH", "change"}, {"DELETE", "delete"}};
        const auto action = actions.find(r_.method);
        const bool fixed = e->key == "core.objectchange" || e->key == "core.objecttype" || e->key == "core.datafile" || e->key == "core.job";
        if (action == actions.end() || (!id.empty() && r_.method == "POST") || ((fixed || tracing || pathing) && !reading)) return {405, {{"detail", "Method \"" + r_.method + "\" not allowed."}}};
        if ((!reading && !r_.may_write) || !s_.viewer.can(action->second, *e)) return {403, {{"detail", "You do not have permission to perform this action."}}};
        if (reading) {
            if (id.empty()) return list(*e);
            const Json row = s_.allowed(*e, std::stoll(id));
            if (pathing) return row.is_null() || !passes_through(*e) ? missing() : cable_paths(*e, row);
            if (row.is_null()) return missing(*e);
            if (tracing) {
                if (!is_path_endpoint(*e)) return missing();
                if (arg(r_.args, "render") == "svg") return Reply{200, nullptr, {}, "image/svg+xml", trace_drawing(View(s_).connection(*e, row))};
                return {200, trace_json(s_, out_, row)};
            }
            return show(200, *e, row);
        }
        if (s_.config.flag("MAINTENANCE_MODE")) return {503, {{"detail", maintenance_text}}};
        return write(*e, id);
    }

private:
    static Reply missing() { return {404, {{"detail", "Not found."}}}; }

    // ?fields= and ?omit= choose what an object shows, ?exclude=config_context leaves out its config context.
    void choose() {
        const std::string fields = arg(r_.args, "fields"), omit = arg(r_.args, "omit");
        if (!fields.empty()) return out_.show(names_in(fields));
        std::set<std::string> left = names_in(omit);
        if (arg(r_.args, "exclude") == "config_context") left.insert("config_context");
        if (!left.empty()) out_.omit(std::move(left));
    }

    // Ports that a cable path can run through; their paths action lists the cable paths that pass them.
    static bool passes_through(const Entry& e) {
        return e.key == "dcim.frontport" || e.key == "dcim.rearport" || e.key == "circuits.circuittermination" || e.key == "circuits.virtualcircuittermination";
    }
    // Stored cable paths with this termination among their nodes. Their hops follow the same shape as the trace.
    Reply cable_paths(const Entry& e, const Json& row) {
        const std::string node = std::to_string(e.content_type) + ":" + Store::id(e, row).dump();
        const Entry& path = s_.cat.at("dcim.cablepath");
        Json list = Json::array();
        for (const Json& found : s_.db.query("SELECT id FROM dcim_cablepath WHERE _nodes LIKE ?1 ORDER BY id", {"%\"" + node + "\"%"})) {
            const Json cp = s_.get(path, found["id"]);
            list.push_back({{"id", cp["id"]}, {"path", trace_json(s_, out_, {{"_path_id", cp["id"]}})}, {"is_active", cp["is_active"] == 1}, {"is_complete", cp["is_complete"] == 1}, {"is_split", cp["is_split"] == 1}});
        }
        return {200, list};
    }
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

    // ?start=ID: the objects from that ID on, by ID, with no count; for lists too long to count.
    Reply from_id(const Entry& e) {
        const std::string start = arg(r_.args, "start");
        const auto given = [&](string_view name) { return std::ranges::any_of(r_.args, [&](const auto& a) { return a.first == name; }); };
        if (!all_digits(start) || start.size() > 18) throw Rejected(400, Json::array({"Invalid 'start' parameter: must be a non-negative integer."}));
        if (given("offset")) throw Rejected(400, Json::array({"'start' and 'offset' are mutually exclusive."}));
        if (given("ordering")) throw Rejected(400, Json::array({"Ordering cannot be specified in conjunction with cursor-based pagination."}));
        const long limit = paging(s_, r_).limit;
        const std::string pk(e.pk->column);
        Query q = s_.visible(e);
        q.filter(r_.args);
        q.where("o.\"" + pk + "\" >= " + q.param(Json(std::stoll(start))));
        q.order(pk);
        const std::string brief = arg(r_.args, "brief");
        Json results = Json::array();
        Json last;
        for (const Json& row : q.rows(s_.db, limit ? limit : -1)) results.push_back(brief == "true" || brief == "1" ? out_.nested(e, row) : out_.full(e, row)), last = row[pk];
        Json next;
        if (limit && std::int64_t(results.size()) == limit) {
            std::multimap<std::string, std::string> all{{"limit", std::to_string(limit)}, {"start", std::to_string(last.get<std::int64_t>() + 1)}};
            for (const auto& [k, v] : r_.args)
                if (k != "limit" && k != "start" && k != "offset") all.emplace(k, v);
            std::string url = r_.base + r_.path;
            for (char mark = '?'; const auto& [k, v] : all) url += mark + url_encode(k) + "=" + url_encode(v), mark = '&';
            next = url;
        }
        return finish({200, {{"count", nullptr}, {"next", next}, {"previous", nullptr}, {"results", results}}});
    }

    Reply list(const Entry& e) {
        // ?start=ID pages by ID, unless the list has a filter of its own named start (ASN ranges)
        if (std::ranges::any_of(r_.args, [](const auto& a) { return a.first == "start"; }) && !find_field(*e.model, "start")) return from_id(e);
        const Paging page = paging(s_, r_);
        Query q = s_.visible(e);
        q.filter(r_.args);
        if (const std::string by = arg(r_.args, "ordering"); !by.empty()) q.order(by);
        const std::int64_t total = q.count(s_.db);
        const std::string brief = arg(r_.args, "brief");
        Json results = Json::array();
        for (const Json& row : q.rows(s_.db, page.limit_for(total), page.offset)) results.push_back(brief == "true" || brief == "1" ? out_.nested(e, row) : out_.full(e, row));
        return finish({200, page.reply(r_, total, results)});
    }

    Reply write(const Entry& e, const std::string& id) {
        Json data;
        if (r_.form) data = form_data(s_, e, *r_.form, r_.method == "PATCH");
        else if (!r_.body.empty()) {
            data = parse_json(r_.body);
            if (data.is_discarded()) return {400, {{"detail", "JSON parse error - the request body is not valid JSON."}}};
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

std::string arg(const Query::Args& args, string_view name) {
    for (const auto& [k, v] : args)
        if (k == name) return v;
    return "";
}
Paging paging(const Store& store, const ApiRequest& request) {
    const auto number = [&](const char* name, long fallback) {
        const std::string v = arg(request.args, name);
        if (v.empty()) return fallback;
        if (!all_digits(v) || v.size() > 9) throw BadRequest(std::string("invalid ") + name);
        return std::stol(v);
    };
    const long most = store.config.number("MAX_PAGE_SIZE");
    long limit = number("limit", store.config.number("PAGINATE_COUNT"));
    if (most && (limit == 0 || limit > most)) limit = most;
    return {limit, number("offset", 0)};
}

Json Paging::reply(const ApiRequest& r, std::int64_t total, const Json& results) const {
    const long size = limit_for(total);
    const auto at = [&](long o) {
        std::multimap<std::string, std::string> all{{"limit", std::to_string(size)}};
        if (o > 0) all.emplace("offset", std::to_string(o));
        for (const auto& [k, v] : r.args)
            if (k != "limit" && k != "offset") all.emplace(k, v);
        std::string url = r.base + r.path;
        for (char mark = '?'; const auto& [k, v] : all) url += mark + url_encode(k) + "=" + url_encode(v), mark = '&';
        return url;
    };
    return {{"count", total}, {"next", offset + size < total ? Json(at(offset + size)) : Json()}, {"previous", offset > 0 ? Json(at(std::max(0L, offset - size))) : Json()}, {"results", results}};
}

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

// The format suffix of the REST framework: /api/dcim/sites.json is the list, /api/dcim/sites/5.json the object, the same as without it.
static std::string without_format(const std::string& path) {
    const std::string base = path.ends_with('/') ? path.substr(0, path.size() - 1) : path;
    if (!base.ends_with(".json") || base.size() <= 5) return path;
    std::string out = base.substr(0, base.size() - 5);
    return out.ends_with('/') ? out : out + '/';
}

Reply handle_api(Store& store, const Peppers& peppers, const ApiRequest& request_in) {
    ApiRequest request = request_in;
    request.path = without_format(request_in.path);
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
    Json in = parse_json(request.body);
    Json errors = Json::object();
    for (const char* f : {"username", "password"})
        if (!in.is_object() || !in.contains(f) || !in[f].is_string()) errors[f] = {"This field is required."};
    if (!errors.empty()) return {400, errors};
    const Config config = Config::load(db);
    if (config.flag("MAINTENANCE_MODE")) return {503, {{"detail", maintenance_text}}};
    // LDAP first, as at the login page; an account from LDAP has no local password.
    const auto outside = ldap_sign_in(db, in["username"], in["password"]);
    const auto session = outside ? sign_in_user(db, *outside, false) : sign_in(db, in["username"], in["password"], false);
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
