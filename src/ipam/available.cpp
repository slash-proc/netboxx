// /api/ipam/.../available-ips|prefixes|vlans|asns/: what is still free, and taking the next free ones.
#include <algorithm>
#include <format>
#include <set>

#include "core/serialize.hpp"
#include "ipam/space.hpp"
#include "ipam/tabs.hpp"
#include "web/parts.hpp"

namespace nbx {
namespace {

struct Pool {  // one kind of free thing below one kind of parent
    const char *parent, *path, *makes;
};
const Pool pools[]{{"ipam.prefix", "available-ips", "ipam.ipaddress"}, {"ipam.iprange", "available-ips", "ipam.ipaddress"}, {"ipam.prefix", "available-prefixes", "ipam.prefix"},
                   {"ipam.vlangroup", "available-vlans", "ipam.vlan"}, {"ipam.asnrange", "available-asns", "ipam.asn"}};

const Reply none_left{409, {{"detail", "Insufficient resources are available to satisfy the request"}}};

std::optional<std::int64_t> whole(const Json& v) {
    if (v.is_number_integer()) return v.get<std::int64_t>();
    if (v.is_string() && all_digits(v) && v.get_ref<const std::string&>().size() < 10) return std::stoll(v.get<std::string>());
    if (v.is_number_float() && v == double(std::int64_t(v))) return std::int64_t(v);
    return {};
}

std::vector<std::int64_t> free_numbers(std::vector<Span> within, const std::vector<Json>& used, size_t limit) {
    std::vector<Span> taken;
    for (const Json& u : used) taken.push_back({Number(u.begin()->get<std::int64_t>()), Number(u.begin()->get<std::int64_t>())});
    std::vector<std::int64_t> out;
    std::ranges::sort(within, {}, &Span::first);
    for (const Span& w : within)
        for (const Span& s : gaps(w, taken))
            for (Number n = s.first; n <= s.last; ++n) {
                if (out.size() == limit) return out;
                out.push_back(std::int64_t(n));
            }
    return out;
}
std::vector<std::int64_t> free_vlans(Db& db, const Json& group, size_t limit) {
    std::vector<Span> within;
    for (const Json& r : Json::parse(group["vid_ranges"].get<std::string>())) within.push_back({Number(r[0].get<int>()), Number(r[1].get<int>())});
    return free_numbers(within, db.query("SELECT vid FROM ipam_vlan WHERE group_id = ?1", {group["id"]}), limit);
}
std::vector<std::int64_t> free_asns(Db& db, const Json& range, size_t limit) {
    return free_numbers({{Number(range["start"].get<std::int64_t>()), Number(range["end"].get<std::int64_t>())}}, db.query("SELECT asn FROM ipam_asn WHERE asn BETWEEN ?1 AND ?2", {range["start"], range["end"]}), limit);
}
std::vector<Number> free_ips(Db& db, const Json& row, bool range, size_t limit) {
    std::vector<Number> out;
    if (limit) free_addresses(db, row, range, [&](Span s) {
        for (Number n = s.first;; ++n) {
            out.push_back(n);
            if (out.size() == limit) return false;
            if (n == s.last) return true;
        }
    });
    return out;
}

class Answer {
public:
    Answer(ApiCall& c, const Pool& pool, const Json& parent)
        : c_(c), s_(c.store), out_(s_, c.req.base), pool_(pool), row_(parent), range_(std::string_view(pool.parent) == "ipam.iprange"), what_(pool.path + sizeof "available-" - 1) {
        if (what_ == "ips" || what_ == "prefixes") address_ = &row_[range_ ? "start_address" : "prefix"];
    }

    Reply list() {
        const auto nested = [&](const char* key, const Json& id) { return id.is_null() ? Json() : out_.nested(s_.cat.at(key), s_.get(s_.cat.at(key), id)); };
        Json body = Json::array();
        if (what_ == "asns") {
            const Json rir = nested("ipam.rir", row_["rir_id"]);
            for (const auto n : free_asns(s_.db, row_, limit())) body.push_back({{"rir", rir}, {"asn", n}});
        } else if (what_ == "vlans") {
            const Json group = nested("ipam.vlangroup", row_["id"]);
            for (const auto n : free_vlans(s_.db, row_, limit())) body.push_back({{"vid", n}, {"group", group}});
        } else {
            const Json vrf = nested("ipam.vrf", row_["vrf_id"]);
            const int family = ip_family(*address_);
            if (what_ == "prefixes")
                for (const Block& b : free_prefixes(s_.db, row_)) body.push_back({{"family", family}, {"prefix", ip_text(b.first, family) + "/" + std::to_string(b.length)}, {"vrf", vrf}});
            else
                for (const Number n : free_ips(s_.db, row_, range_, limit())) body.push_back({{"family", family}, {"address", ip_text(n, family) + "/" + std::to_string(ip_length(*address_))}, {"vrf", vrf}});
        }
        return {200, body};
    }

    Reply create() {
        Json given = c_.req.body.empty() ? Json::object() : parse_json(c_.req.body);
        if (given.is_discarded()) return {400, {{"detail", "JSON parse error - the request body is not valid JSON."}}};
        const bool several = given.is_array();
        Json wanted = several ? given : Json::array({given});
        Writer w(s_, {s_.viewer, new_request_id(), "", c_.req.path, c_.req.method});
        for (const auto& [k, v] : c_.req.args) w.actor.args[k] = v;
        const Entry& made = s_.cat.at(pool_.makes);
        if (Json errors = each(wanted, [&](const Json& x) { return wrong(w, made, x); }); !errors.is_null()) return {400, errors};

        Transaction t(s_.db);  // from here on nobody else can take them
        if (!assign(wanted)) return none_left;
        w.defer_check = true;
        std::vector<std::int64_t> ids;
        const Json errors = each(wanted, [&](const Json& x) -> Json {
            w.actor.message = x.contains("changelog_message") && x["changelog_message"].is_string() ? x["changelog_message"].get<std::string>() : "";
            Transaction one(s_.db);
            try {
                ids.push_back(w.create(made, x));
                one.commit();
                return nullptr;
            } catch (const Rejected& why) {
                if (why.status != 400) throw;
                s_.forget();
                return why.body;
            }
        });
        if (!errors.is_null()) { s_.forget(); return {400, several ? errors : errors[0]}; }
        for (const auto id : ids)
            if (s_.allowed(made, id, "add").is_null()) denied();
        w.commit(t);
        Json body = Json::array();
        for (const auto id : ids) body.push_back(out_.full(made, s_.get(made, id)));
        return {201, several ? body : body[0]};
    }

private:
    // As for lists of objects, but numbers that make no sense count as not given.
    size_t limit() const {
        const auto normal = s_.config.number("PAGINATE_COUNT"), most = s_.config.number("MAX_PAGE_SIZE");
        std::int64_t n = normal;
        for (const auto& [k, v] : c_.req.args)
            if (k == "limit") n = all_digits(v) && v.size() < 10 ? std::stoll(v) : normal;
        if (n == 0) n = most;
        if (most) n = std::min(n, most);
        return size_t(n ? n : 100000);
    }

    // Errors by position with {} for what is fine, or null.
    template <class F> static Json each(const Json& items, F&& check) {
        Json all = Json::array();
        bool any = false;
        for (const Json& x : items) {
            Json e = check(x);
            any |= !e.is_null();
            all.push_back(e.is_null() ? Json::object() : std::move(e));
        }
        return any ? all : Json();
    }

    // What the request itself gets wrong, before anything is looked for.
    Json wrong(Writer& w, const Entry& made, const Json& x) const {
        if (!x.is_object()) return {{all_fields, {"Invalid data. Expected a dictionary, but got " + std::string(x.is_string() ? "str" : x.is_array() ? "list" : x.is_boolean() ? "bool" : x.is_null() ? "NoneType" : "int") + "."}}};
        const auto say = [](const char* field, const std::string& text) -> Json { return {{field, {text}}}; };
        if (what_ == "prefixes" || what_ == "ips") {
            const int family = ip_family(*address_), longest = ip_bits(family);
            const Json size = x.contains("prefix_length") ? x["prefix_length"] : Json();
            if (what_ == "prefixes") {
                if (size.is_null()) return {{"prefix_length", "this field can not be missing"}};
                if (!size.is_number_integer() && !size.is_boolean()) return {{"prefix_length", "this field must be int type"}};
                if (size.is_number() && size > longest) return {{"prefix_length", std::format("Invalid prefix length ({}) for IPv{}", size.dump(), family)}};
                return nullptr;
            }
            if (!x.contains("prefix_length")) return nullptr;
            if (size.is_null()) return say("prefix_length", "This field may not be null.");
            const auto n = whole(size);
            if (!n) return say("prefix_length", "A valid integer is required.");
            if (*n < ip_length(*address_)) return {{"prefix_length", std::format("Prefix length must be greater than or equal to the parent mask length ({})", ip_length(*address_))}};
            if (*n > longest) return {{"prefix_length", std::format("Invalid prefix length ({}) for IPv{}", *n, family == 4 ? 6 : 4)}};  // the original has these the wrong way round
            return nullptr;
        }
        Json some = Json::object();
        static const std::set<std::string> checked{"name", "site", "tenant", "status", "role", "description", "tags", "custom_fields"};
        for (const auto& [k, v] : x.items())
            if (what_ == "vlans" ? checked.contains(k) : k == "description") some[k] = v;
        if (what_ == "asns" && x.value("description", Json()) == "") return say("description", "This field may not be blank.");
        Json errors = w.input_errors(made, some);
        if (what_ == "vlans" && !x.contains("name")) {
            if (errors.is_null()) errors = Json::object();
            errors["name"] = {"This field is required."};
        }
        return errors;
    }

    bool assign(Json& wanted) const {
        if (what_ == "asns" || what_ == "vlans") {
            const auto free = what_ == "asns" ? free_asns(s_.db, row_, wanted.size()) : free_vlans(s_.db, row_, wanted.size());
            if (free.size() < wanted.size()) return false;
            for (size_t i = 0; i < wanted.size(); ++i) {
                if (what_ == "asns") wanted[i]["rir"] = row_["rir_id"], wanted[i]["asn"] = free[i];
                else wanted[i]["vid"] = free[i], wanted[i]["group"] = row_["id"];
            }
            return true;
        }
        const int family = ip_family(*address_);
        if (what_ == "ips") {
            const auto free = free_ips(s_.db, row_, range_, wanted.size());
            if (free.size() < wanted.size()) return false;
            for (size_t i = 0; i < wanted.size(); ++i) {
                const auto length = wanted[i].contains("prefix_length") ? *whole(wanted[i]["prefix_length"]) : ip_length(*address_);
                wanted[i].erase("prefix_length");
                wanted[i]["address"] = ip_text(free[i], family) + "/" + std::to_string(length), wanted[i]["vrf"] = row_["vrf_id"];
            }
            return true;
        }
        std::vector<Block> free = free_prefixes(s_.db, row_);
        for (Json& x : wanted) {
            const int size = x["prefix_length"].is_boolean() ? int(x["prefix_length"].get<bool>()) : int(std::max<std::int64_t>(x["prefix_length"].get<std::int64_t>(), -1));
            const auto at = std::ranges::find_if(free, [&](const Block& b) { return size >= b.length; });
            if (at == free.end()) return false;
            const Block b = *at;
            const Number taken = prefix_span(ip_stored(b.first, family, size)).last, end = prefix_span(ip_stored(b.first, family, b.length)).last;
            const auto next = free.erase(at);
            if (taken < end) {
                const auto rest = blocks({taken + 1, end}, family);
                free.insert(next, rest.begin(), rest.end());
            }
            x["prefix"] = ip_text(b.first, family) + "/" + std::to_string(size), x["vrf"] = row_["vrf_id"];
        }
        return true;
    }

    ApiCall& c_;
    Store& s_;
    Serializer out_;
    const Pool& pool_;
    const Json& row_;
    const bool range_;
    const std::string what_;
    const Json* address_ = nullptr;  // the parent's
};

std::optional<Reply> available_api(ApiCall& c) {
    const std::string& path = c.req.path;
    const auto at = path.find("/available-");
    if (!path.starts_with("/api/ipam/") || at == std::string::npos || !path.ends_with('/')) return {};
    const auto [list, id] = split_id(path.substr(0, at + 1));
    const Entry* parent = c.store.cat.by_api_path(list);
    const std::string what = path.substr(at + 1, path.size() - at - 2);
    const auto pool = std::ranges::find_if(pools, [&](const Pool& p) { return parent && parent->key == p.parent && what == p.path; });
    if (pool == std::end(pools) || !all_digits(id) || id.size() > 18) return {};
    const std::string& method = c.req.method;
    if (method == "OPTIONS") return {};  // answered with everyone else's
    const char* action = method == "GET" || method == "HEAD" ? "view" : method == "POST" ? "add" : method == "DELETE" ? "delete" : "change";
    if ((!c.reading() && !c.req.may_write) || !c.store.viewer.can(action, c.store.cat.at(pool->makes))) denied();
    if (!c.reading() && method != "POST") return Reply{405, {{"detail", "Method \"" + method + "\" not allowed."}}};
    const Json row = c.store.allowed(*parent, std::stoll(id));
    if (row.is_null()) return Reply{404, {{"detail", "No " + std::string(parent->model->class_name) + " matches the given query."}}};
    if (!c.reading() && c.store.config.flag("MAINTENANCE_MODE")) return Reply{503, {{"detail", maintenance_text}}};
    Answer answer(c, *pool, row);
    return c.reading() ? answer.list() : answer.create();
}

}  // namespace

extern const Part ipam_part;
const Part ipam_part{.page = ipam_page, .api = available_api, .object = tabs_object, .list = nullptr};

}  // namespace nbx
