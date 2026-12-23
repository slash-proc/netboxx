#include "extras/objects.hpp"

#include <algorithm>
#include <cmath>
#include <ctime>
#include <format>

#include "core/ip.hpp"

namespace nbx {
namespace {
using namespace py;

Json parsed(const Json& v) { return v.is_string() ? Json::parse(v.get_ref<const std::string&>(), nullptr, false) : v; }

bool secret(const Entry& e, string_view field) {
    static const std::set<std::pair<string_view, string_view>> all{
        {"users.user", "password"}, {"users.token", "plaintext"}, {"users.token", "hmac_digest"}, {"users.token", "pepper_id"}, {"extras.webhook", "secret"}, {"core.datasource", "parameters"},
        {"wireless.wirelesslan", "auth_psk"}, {"wireless.wirelesslink", "auth_psk"}, {"vpn.ikepolicy", "preshared_key"}, {"ipam.fhrpgroup", "auth_key"}};
    // Keys that belong into a device's configuration are for templates to read; those of NetBox itself are not.
    return (e.model->app == "users" || e.model->app == "core" || e.model->app == "extras") && all.contains({e.key, field});
}
bool hidden_model(const Entry& e) { return e.key.starts_with("django") || e.key == "core.autosyncrecord" || e.key == "core.configrevision" || e.key == "extras.cachedvalue" || e.key == "core.managedfile"; }

// --- Times and addresses ---

struct Time : Object {
    std::tm at{};
    std::string fraction;
    bool day_only;
    Time(const std::string& stored, bool day_only) : day_only(day_only) {
        std::sscanf(stored.c_str(), "%d-%d-%d%*c%d:%d:%d", &at.tm_year, &at.tm_mon, &at.tm_mday, &at.tm_hour, &at.tm_min, &at.tm_sec);
        at.tm_year -= 1900, at.tm_mon -= 1;
        if (const auto dot = stored.find('.'); dot != std::string::npos) fraction = stored.substr(dot, 7);
        if (fraction.find_first_not_of(".0Z") == std::string::npos) fraction.clear();
        const auto t = timegm(&at);
        gmtime_r(&t, &at);
    }
    std::string type() const override { return day_only ? "datetime.date" : "datetime.datetime"; }
    std::string shown(const char* between) const {
        const std::string day = std::format("{:04}-{:02}-{:02}", at.tm_year + 1900, at.tm_mon + 1, at.tm_mday);
        return day_only ? day : day + between + std::format("{:02}:{:02}:{:02}", at.tm_hour, at.tm_min, at.tm_sec) + fraction + "+00:00";
    }
    std::string str() override { return shown(" "); }
    std::string repr() override { return type() + "(" + shown(" ") + ")"; }
    std::string key() override { return "time " + shown(" "); }
    bool equals(const Value& o) override { const Time* t = o.as<Time>(); return t && t->shown(" ") == shown(" "); }
    std::optional<int> compare(const Value& o) override {
        const Time* t = o.as<Time>();
        if (!t || t->day_only != day_only) return {};
        const auto c = shown(" ") <=> t->shown(" ");
        return c < 0 ? -1 : c > 0 ? 1 : 0;
    }
    std::string print(const std::string& how) const {
        if (how.empty()) return {};
        std::string out(std::min<size_t>(how.size() * 40 + 100, 100000), '\0');
        out.resize(std::strftime(out.data(), out.size(), how.c_str(), &at));
        return out;
    }
    std::string format(const std::string& spec) override { return spec.empty() ? str() : print(spec); }
    std::optional<Value> attribute(const std::string& n) override {
        const std::map<std::string, int> parts{{"year", at.tm_year + 1900}, {"month", at.tm_mon + 1}, {"day", at.tm_mday}, {"hour", at.tm_hour}, {"minute", at.tm_min}, {"second", at.tm_sec}};
        if (const auto p = parts.find(n); p != parts.end() && (!day_only || at.tm_year == 0 || (n != "hour" && n != "minute" && n != "second"))) return Value(p->second);
        const auto self = std::static_pointer_cast<Time>(shared_from_this());
        if (n == "isoformat") return function(n, [self](Args& a) { return Value(self->shown(a.list.empty() ? "T" : py::str(a.list[0]).c_str())); }, "datetime");
        if (n == "strftime") return function(n, [self](Args& a) { return Value(self->print(py::str(*bind(a, "strftime", {"format"}, 1).v[0]))); }, "datetime");
        if (n == "weekday") return function(n, [self](Args&) { return Value((self->at.tm_wday + 6) % 7); }, "datetime");
        if (n == "timestamp" && !day_only) return function(n, [self](Args&) { std::tm t = self->at; return Value(double(timegm(&t)) + (self->fraction.empty() ? 0 : std::stod("0" + self->fraction))); }, "datetime");
        if (n == "date" && !day_only) return function(n, [self](Args&) { return Value(std::make_shared<Time>(self->shown(" ").substr(0, 10) + "T00:00:00", true)); }, "datetime");
        return {};
    }
};

// Addresses as the netaddr library has them.
struct Net : Object {
    std::vector<std::uint8_t> bytes;
    int prefix;     // -1: a bare address
    bool network;   // netaddr's IPNetwork
    Net(std::vector<std::uint8_t> b, int prefix, bool network) : bytes(std::move(b)), prefix(prefix), network(network) {}
    int bits() const { return int(bytes.size()) * 8; }
    std::string type() const override { return network ? "netaddr.ip.IPNetwork" : "netaddr.ip.IPAddress"; }
    std::string str() override { return shown(); }
    std::string shown() const {
        Json::binary_t raw;
        raw.push_back(bytes.size() == 4 ? 4 : 6);
        raw.insert(raw.end(), bytes.begin(), bytes.end());
        raw.push_back(std::uint8_t(network ? prefix : bits()));
        return ip_text(Json::binary(raw), network);
    }
    std::string repr() override { return std::string(network ? "IPNetwork" : "IPAddress") + "('" + str() + "')"; }
    std::string key() override { return "net " + str(); }
    bool equals(const Value& o) override { const Net* n = o.as<Net>(); return n && n->shown() == shown(); }
    std::optional<int> compare(const Value& o) override {
        const Net* n = o.as<Net>();
        if (!n) return {};
        const auto a = std::tuple(bytes.size(), bytes, prefix), b = std::tuple(n->bytes.size(), n->bytes, n->prefix);
        return a < b ? -1 : a > b ? 1 : 0;
    }
    std::shared_ptr<Net> masked(bool ones, bool as_network = false) const {  // the first or last address
        auto b = bytes;
        for (int i = std::max(prefix, 0); i < bits(); ++i) { const auto bit = std::uint8_t(0x80 >> (i % 8)); if (ones) b[size_t(i / 8)] |= bit; else b[size_t(i / 8)] &= std::uint8_t(~bit); }
        return std::make_shared<Net>(b, as_network ? prefix : -1, as_network);
    }
    static std::shared_ptr<Net> mask(size_t size, int prefix, bool host) {
        std::vector<std::uint8_t> b(size, 0);
        for (int i = 0; i < int(size) * 8; ++i) if ((i < prefix) != host) b[size_t(i / 8)] |= std::uint8_t(0x80 >> (i % 8));
        return std::make_shared<Net>(b, -1, false);
    }
    std::optional<Int> whole() override {
        if (network) return {};
        Int n = 0;
        if (bytes.size() == 16 && bytes[0] & 0x80) return {};  // beyond what we count with
        for (const auto b : bytes) n = n * 256 + b;
        return n;
    }
    std::optional<Value> operate(string_view op, const Value& other, bool reversed) override {
        if (network || !other.integer() || (op != "+" && op != "-") || (reversed && op == "-")) return {};
        Int add = op == "+" ? other.as_int() : -other.as_int();
        auto b = bytes;
        for (size_t i = b.size(); i-- > 0;) { const Int sum = Int(b[i]) + add; b[i] = std::uint8_t(sum & 0xFF), add = sum >> 8; }
        if (add != 0) py::fail("IndexError", "result outside valid IP address boundary!");
        return Value(std::make_shared<Net>(b, -1, false));
    }
    std::optional<bool> contains(const Value& o) override {
        const Net* n = o.as<Net>();
        if (!network || !n || n->bytes.size() != bytes.size() || (n->network && n->prefix < prefix)) return false;
        return Net(n->bytes, prefix, true).masked(false)->bytes == masked(false)->bytes;
    }
    std::optional<Value> attribute(const std::string& n) override {
        if (n == "version") return Value(bytes.size() == 4 ? 4 : 6);
        if (n == "is_private" || n == "is_global" || n == "is_unique_local") return function(n, [b = bytes, n](Args&) {
            const bool v4 = b.size() == 4, ula = !v4 && (b[0] & 0xFE) == 0xFC, own = v4 ? b[0] == 10 || (b[0] == 172 && (b[1] & 0xF0) == 16) || (b[0] == 192 && b[1] == 168) : ula || (b[0] == 0xFE && (b[1] & 0xC0) == 0x80);
            return Value(n == "is_private" ? own : n == "is_unique_local" ? ula : !own);
        }, "netaddr");
        if (n == "format" || n == "ipv4" || n == "ipv6") return {};
        if (!network) return {};
        if (n == "ip") return Value(std::make_shared<Net>(bytes, -1, false));
        if (n == "prefixlen") return Value(prefix);
        if (n == "network") return Value(masked(false));
        if (n == "cidr") return Value(masked(false, true));
        if (n == "netmask") return Value(mask(bytes.size(), prefix, false));
        if (n == "hostmask") return Value(mask(bytes.size(), prefix, true));
        if (n == "broadcast") return bytes.size() == 4 && prefix < 31 ? Value(masked(true)) : Value();
        if (n == "first" || n == "last") { const auto w = masked(n == "last")->whole(); return w ? std::optional(Value(*w)) : std::nullopt; }
        if (n == "size") return bits() - prefix < 126 ? Value(Int(1) << (bits() - prefix)) : Value(std::ldexp(1.0, bits() - prefix));
        return {};
    }
};
Value net_value(const Json& stored) {
    if (!stored.is_binary()) return {};
    const auto& b = stored.get_binary();
    if (b.size() < 6) return {};
    return Value(std::make_shared<Net>(std::vector<std::uint8_t>(b.begin() + 1, b.end() - 1), b.back(), true));
}

Value field_value(const Field& f, const Json& raw) {
    if (raw.is_null()) return {};
    switch (f.type) {
        case Type::Boolean: return raw != 0;
        case Type::DateTime: return Value(std::make_shared<Time>(raw.get<std::string>(), false));
        case Type::Date: return Value(std::make_shared<Time>(raw.get<std::string>() + "T00:00:00", true));
        case Type::IpAddress: case Type::IpNetwork: return net_value(raw);
        case Type::Decimal: {
            const double d = raw.is_number() ? raw.get<double>() : std::strtod(raw.get<std::string>().c_str(), nullptr);
            return Value(Decimal{Int(std::llround(d * std::pow(10.0, f.decimal_places))), f.decimal_places});
        }
        case Type::Json: case Type::Array: return from_json(parsed(raw));
        case Type::Binary: return {};
        default: return from_json(raw);
    }
}

// --- Objects ---

struct Row : Object {
    World& w;
    const Entry& e;
    Json row;
    Row(World& w, const Entry& e, Json row) : w(w), e(e), row(std::move(row)) {}
    Json id() const { return Store::id(e, row); }
    std::string type() const override { return std::string(e.model->app) + ".models." + std::string(e.model->class_name); }
    std::string str() override { return w.s.display(e, row); }
    std::string repr() override { return "<" + std::string(e.model->class_name) + ": " + str() + ">"; }
    std::string key() override { return "row " + e.key + " " + id().dump(); }
    bool equals(const Value& o) override { const Row* r = o.as<Row>(); return r && &r->e == &e && r->id() == id(); }
    std::optional<Value> attribute(const std::string& n) override;
    std::optional<Value> special(const std::string& n);
};

struct Rows : Object {  // a manager or a queryset
    World& w;
    const Entry& e;
    bool manager = false;
    const Entry* owner = nullptr;
    Json owner_id;
    std::optional<Link> link;
    struct Test { Json match; bool negated = false; };
    std::vector<Test> tests;
    Query::Args args;            // filters of ours, for the few relations that are more than a link
    std::string order;
    bool backwards = false, empty = false;
    std::optional<std::vector<Json>> found;

    Rows(World& w, const Entry& e) : w(w), e(e) {}
    std::shared_ptr<Rows> copy() const {
        auto r = std::make_shared<Rows>(w, e);
        r->owner = owner, r->owner_id = owner_id, r->link = link, r->tests = tests, r->args = args, r->order = order, r->backwards = backwards, r->empty = empty;
        return r;
    }
    std::string type() const override { return manager ? "django.db.models.manager.Manager" : "django.db.models.query.QuerySet"; }
    Query query() const {
        Query q(w.s.cat, e);
        q.seen_by(w.s.db, 0, true);
        try {
            if (owner) q.related_to(*owner, owner_id, *link);
            if (!args.empty()) q.filter(args);
            for (const Test& t : tests) { const std::string sql = q.match(t.match, 0); q.where(t.negated ? "NOT " + sql : sql); }
            if (!order.empty()) q.order(order);
        } catch (const BadRequest& why) { py::fail("FieldError", why.what()); }
        if (empty) q.where("0");
        return q;
    }
    const std::vector<Json>& all() {
        if (!found) {
            step(50);
            try { found = query().rows(w.s.db); } catch (const BadRequest& why) { py::fail("FieldError", why.what()); }
            if (backwards) std::ranges::reverse(*found);
            for (const Json& r : *found) step(), spend(200 + r.size() * 40);
        }
        return *found;
    }
    std::int64_t count() { return found ? std::int64_t(found->size()) : (step(50), query().count(w.s.db)); }
    std::string repr() override {
        if (manager) return "<" + type() + " object>";
        std::string out = "<QuerySet [";
        const auto& rows = all();
        for (size_t i = 0; i < rows.size() && i < 20; ++i) out += (i ? ", " : "") + py::repr(object_value(w, e, rows[i]));
        return out + (rows.size() > 20 ? ", '...(remaining elements truncated)...']>" : "]>");
    }
    bool truth() override { return manager || !all().empty(); }
    std::optional<Values> iterate() override {
        if (manager) return {};
        Values out;
        for (const Json& r : all()) out.push_back(object_value(w, e, r));
        return out;
    }
    std::optional<size_t> length() override { return manager ? std::nullopt : std::optional(all().size()); }
    std::optional<bool> contains(const Value& o) override {
        const Row* r = o.as<Row>();
        return !manager && r && &r->e == &e && std::ranges::any_of(all(), [&](const Json& x) { return Store::id(e, x) == r->id(); });
    }
    std::optional<Value> item(const Value& i) override {
        if (manager || !i.integer()) return {};
        const auto& rows = all();
        if (i.as_int() < 0) py::fail("ValueError", "Negative indexing is not supported.");
        if (i.as_int() >= Int(rows.size())) return {};
        return object_value(w, e, rows[size_t(i.as_int())]);
    }

    static Json plain(const Value& v) {  // what a filter compares with
        if (const Row* r = v.as<Row>()) return r->id();
        if (Rows* r = v.as<Rows>()) { Json ids = Json::array(); for (const Json& x : r->all()) ids.push_back(Store::id(r->e, x)); return ids; }
        if (v.none()) return nullptr;
        if (v.boolean()) return v.as_int() != 0;
        if (v.integer()) return std::int64_t(v.as_int());
        if (v.number()) return v.as_double();
        if (v.seq()) { Json all = Json::array(); for (const Value& x : v.seq()->v) all.push_back(plain(x)); return all; }
        return py::str(v);
    }
    std::string path(std::string p) const {  // "pk" is whatever the key is called
        for (size_t at = 0; at != std::string::npos;) {
            const auto end = p.find("__", at);
            if (p.substr(at, end == std::string::npos ? end : end - at) == "pk") p.replace(at, 2, "id");
            at = end == std::string::npos ? end : p.find("__", at) + 2;
        }
        return p;
    }
    std::shared_ptr<Rows> filtered(Args& a, bool negated) const {
        if (!a.list.empty()) py::fail("TypeError", "Only keyword arguments can be used to filter here.");
        auto r = copy();
        Json match = Json::object();
        for (const auto& [name, v] : a.named) {
            const std::string p = path(name);
            if (v.none() && !p.ends_with("__isnull")) match[p.ends_with("__exact") ? p.substr(0, p.size() - 7) + "__isnull" : p + "__isnull"] = true;
            else match[p] = plain(v);
            string_view head(p);
            head = head.substr(0, head.find("__"));
            if (secret(e, head) || p.contains("password") || p.contains("plaintext") || p.contains("hmac_digest")) py::fail("FieldError", "'" + p + "' is not available to templates.");
        }
        if (!match.empty()) r->tests.push_back({match, negated});
        return r;
    }
    Value at(const Json& row, const std::string& path) const {  // "site__name"
        Value v = object_value(w, e, row);
        for (size_t from = 0; from != std::string::npos;) {
            const auto end = path.find("__", from);
            const std::string part = path.substr(from, end == std::string::npos ? end : end - from);
            if (v.none()) return v;
            auto next = v.object() ? v.object()->attribute(part) : std::nullopt;
            if (!next) py::fail("FieldError", "Cannot resolve keyword '" + part + "' into field.");
            v = *next, from = end == std::string::npos ? end : end + 2;
        }
        if (const Row* r = v.as<Row>()) return from_json(r->id());
        return v;
    }
    std::optional<Value> attribute(const std::string& n) override {
        const auto self = std::static_pointer_cast<Rows>(shared_from_this());
        using F = Value (*)(const std::shared_ptr<Rows>&, Args&);
        static const auto same = [](const std::shared_ptr<Rows>& r, Args&) { return Value(r->copy()); };
        static const auto edge = [](const std::shared_ptr<Rows>& r, bool last) { const auto& all = r->all(); return all.empty() ? Value() : object_value(r->w, r->e, last ? all.back() : all.front()); };
        static const std::map<std::string, F> methods{
            {"all", +same}, {"distinct", +same}, {"select_related", +same}, {"prefetch_related", +same}, {"restrict", +same}, {"only", +same}, {"defer", +same}, {"get_queryset", +same},
            {"none", [](const std::shared_ptr<Rows>& r, Args&) { auto c = r->copy(); c->empty = true; return Value(c); }},
            {"filter", [](const std::shared_ptr<Rows>& r, Args& a) { return Value(r->filtered(a, false)); }},
            {"exclude", [](const std::shared_ptr<Rows>& r, Args& a) { return Value(r->filtered(a, true)); }},
            {"count", [](const std::shared_ptr<Rows>& r, Args&) { return Value(r->count()); }},
            {"exists", [](const std::shared_ptr<Rows>& r, Args&) { return Value(r->count() > 0); }},
            {"first", [](const std::shared_ptr<Rows>& r, Args&) { return edge(r, false); }},
            {"last", [](const std::shared_ptr<Rows>& r, Args&) { return edge(r, true); }},
            {"reverse", [](const std::shared_ptr<Rows>& r, Args&) { auto c = r->copy(); c->backwards = !c->backwards; return Value(c); }},
            {"order_by", [](const std::shared_ptr<Rows>& r, Args& a) {
                auto c = r->copy();
                c->order.clear(), c->backwards = false;
                for (const Value& v : a.list) c->order += (c->order.empty() ? "" : ",") + (py::str(v) == "pk" ? "id" : py::str(v) == "-pk" ? "-id" : py::str(v));
                return Value(c);
            }},
            {"get", [](const std::shared_ptr<Rows>& r, Args& a) {
                const auto c = r->filtered(a, false);
                const std::string name(r->e.model->class_name);
                if (c->all().empty()) py::fail("DoesNotExist", name + " matching query does not exist.");
                if (c->all().size() > 1) py::fail("MultipleObjectsReturned", std::format("get() returned more than one {} -- it returned {}!", name, c->all().size()));
                return object_value(r->w, r->e, c->all().front());
            }},
            {"values_list", [](const std::shared_ptr<Rows>& r, Args& a) {
                bool flat = false;
                for (const auto& [k, v] : a.named) flat |= k == "flat" && py::truth(v);
                if (flat && a.list.size() != 1) py::fail("TypeError", "'flat' is not valid when values_list is called with more than one field.");
                if (a.list.empty()) for (const Field& f : r->e.model->fields) if (!secret(r->e, f.name)) a.list.push_back(Value(f.name));
                Values out;
                for (const Json& row : r->all()) {
                    Values parts;
                    for (const Value& f : a.list) parts.push_back(r->at(row, py::str(f)));
                    out.push_back(flat ? parts[0] : tuple(std::move(parts)));
                }
                return list(std::move(out));
            }},
            {"values", [](const std::shared_ptr<Rows>& r, Args& a) {
                if (a.list.empty()) for (const Field& f : r->e.model->fields) if (!secret(r->e, f.name)) a.list.push_back(Value(f.name));
                Values out;
                for (const Json& row : r->all()) {
                    std::vector<std::pair<Value, Value>> parts;
                    for (const Value& f : a.list) parts.emplace_back(f, r->at(row, py::str(f)));
                    out.push_back(dict(std::move(parts)));
                }
                return list(std::move(out));
            }}};
        if (const auto m = methods.find(n); m != methods.end()) return function(n, [self, f = m->second](Args& a) { return f(self, a); }, "QuerySet");
        if (e.key == "extras.tag" && (n == "names" || n == "slugs")) return function(n, [self, n](Args&) {
            Values out;
            for (const Json& r : self->all()) out.push_back(from_json(r[n == "names" ? "name" : "slug"]));
            return list(std::move(out));
        }, "QuerySet");
        static const std::set<std::string> changes{"create", "update", "delete", "bulk_create", "bulk_update", "get_or_create", "update_or_create", "add", "remove", "set", "clear", "raw"};
        if (changes.contains(n)) return Value(std::make_shared<Function>(n, [](Args&) { return Value(); }, "QuerySet", true));
        return {};
    }
};

std::shared_ptr<Rows> related_rows(World& w, const Entry& e, const Json& id, const Link& link) {
    auto r = std::make_shared<Rows>(w, w.s.cat.at(link.target));
    r->owner = &e, r->owner_id = id, r->link = link, r->manager = true;
    return r;
}
std::shared_ptr<Rows> where(World& w, const char* key, Query::Args args) {
    auto r = std::make_shared<Rows>(w, w.s.cat.at(key));
    r->args = std::move(args);
    return r;
}

struct ModelClass : Object {
    World& w;
    const Entry& e;
    ModelClass(World& w, const Entry& e) : w(w), e(e) {}
    std::string type() const override { return "netbox.models.Model"; }
    std::string repr() override { return "<class '" + std::string(e.model->app) + ".models." + std::string(e.model->class_name) + "'>"; }
    std::optional<Value> attribute(const std::string& n) override {
        if (n != "objects") return {};
        auto r = std::make_shared<Rows>(w, e);
        r->manager = true;
        return Value(r);
    }
};

Value ancestors(World& w, const Entry& e, const Json& row, bool self) {
    std::vector<Json> all;
    if (self) all.push_back(row);
    for (Json p = row.value("parent_id", Json()); !p.is_null() && all.size() < 200;) {
        const Json& up = w.s.get(e, p);
        if (up.is_null()) break;
        all.push_back(up), p = up["parent_id"];
    }
    std::ranges::reverse(all);
    return rows_value(w, e, std::move(all));
}

std::optional<Value> Row::special(const std::string& n) {
    const auto self = std::static_pointer_cast<Row>(shared_from_this());
    const auto method = [&](auto f) { return function(n, [self, f](Args& a) { return f(*self, a); }, std::string(e.model->class_name)); };
    const auto flag = [](Args& a, const char* name, bool usual) { const Bound b = bind(a, "method", {name}); return b.has(0) ? py::truth(b.get(0)) : usual; };
    if (n == "pk") return from_json(id());
    if (n == "display") return Value(str());
    if (n == "get_absolute_url") return method([](Row& r, Args&) { return Value(r.e.list_path + r.id().dump() + "/"); });
    if (n == "cf" || n == "custom_field_data") return row.contains("custom_field_data") ? std::optional(from_json(parsed(row["custom_field_data"]))) : std::nullopt;
    if (n == "custom_fields" && row.contains("custom_field_data")) return from_json(w.out.full(e, row).value("custom_fields", Json::object()));
    if (e.tree_path || row.contains("parent_id")) {
        if (n == "get_ancestors") return method([flag](Row& r, Args& a) { return ancestors(r.w, r.e, r.row, flag(a, "include_self", false)); });
        if (n == "get_root") return method([](Row& r, Args&) { const Values all = py::iterate(ancestors(r.w, r.e, r.row, true)); return all.front(); });
        if (n == "level") return Value(py::length(ancestors(w, e, row, false)));
        if (n == "get_children" || n == "get_descendants") return method([flag, deep = n == "get_descendants"](Row& r, Args& a) {
            std::vector<Json> all{r.row};
            for (size_t i = 0; i < all.size() && (deep || i == 0); ++i) {
                Query q(r.w.s.cat, r.e);
                q.where("o.parent_id = " + q.param(Store::id(r.e, all[i])));
                for (Json& c : q.rows(r.w.s.db)) step(), all.push_back(std::move(c));
            }
            if (!deep || !flag(a, "include_self", false)) all.erase(all.begin());
            return rows_value(r.w, r.e, std::move(all));
        });
    }
    if (e.key == "dcim.device" || e.key == "virtualization.virtualmachine") {
        if (n == "primary_ip") { const Json& ip = row[primary_ip_column(w.s, row)]; return object_value(w, w.s.cat.at("ipam.ipaddress"), ip.is_null() ? Json() : w.s.get(w.s.cat.at("ipam.ipaddress"), ip)); }
        if (n == "get_config_context") return method([](Row& r, Args&) { return from_json(config_context_of(r.w, r.e, r.row)); });
        if (n == "get_config_template") return method([](Row& r, Args&) { return object_value(r.w, r.w.s.cat.at("extras.configtemplate"), config_template_of(r.w.s, r.e, r.row)); });
        if (n == "vc_interfaces" && e.key == "dcim.device") return method([](Row& r, Args&) { return Value(where(r.w, "dcim.interface", {{"device_id", r.id().dump()}})); });
        if (n == "ip_addresses") return Value(where(w, "ipam.ipaddress", {{e.key == "dcim.device" ? "device_id" : "virtual_machine_id", id().dump()}}));
    }
    if (row.contains("device_id") || e.key == "virtualization.vminterface") {
        if (n == "parent_object") { const bool vm = e.key == "virtualization.vminterface"; const Entry& p = w.s.cat.at(vm ? "virtualization.virtualmachine" : "dcim.device"); return object_value(w, p, w.s.get(p, row[vm ? "virtual_machine_id" : "device_id"])); }
    }
    if (n == "connected_endpoints" || n == "link_peers") {
        const Json full = w.out.full(e, row);
        if (!full.contains(n)) return {};
        const Entry* t = full.value(n + "_type", Json()).is_string() ? w.s.cat.find(full[n + "_type"].get<std::string>()) : nullptr;
        Values out;
        if (t && full[n].is_array()) for (const Json& x : full[n]) out.push_back(object_value(w, *t, w.s.get(*t, x["id"])));
        return list(std::move(out));
    }
    if (e.key == "dcim.cable" && (n == "a_terminations" || n == "b_terminations")) {
        Values out;
        for (const Json& x : w.out.full(e, row)[n]) { const Entry& t = w.s.cat.at(x["object_type"].get<std::string>()); out.push_back(object_value(w, t, w.s.get(t, x["object_id"]))); }
        return list(std::move(out));
    }
    if (e.key == "dcim.interface" && (n == "is_lag" || n == "is_virtual" || n == "is_bridge" || n == "is_wireless" || n == "is_wired" || n == "is_connectable")) {
        const std::string t = row["type"];
        const bool lag = t == "lag", virt = t == "virtual" || t == "bridge" || lag, radio = t.starts_with("ieee802.11") || t.starts_with("ieee802.15") || t == "other-wireless" || t == "gsm" || t == "cdma" || t == "lte" || t == "4g" || t == "5g";
        return Value(n == "is_lag" ? lag : n == "is_bridge" ? t == "bridge" : n == "is_virtual" ? virt : n == "is_wireless" ? radio : !virt && !radio);
    }
    if (e.key == "ipam.prefix" || e.key == "ipam.ipaddress") {
        if (n == "family") { const Value of = *attribute(e.key == "ipam.prefix" ? "prefix" : "address"); Net* net = of.as<Net>(); return net ? *net->attribute("version") : Value(); }
        if (n == "get_child_ips") return method([](Row& r, Args&) { return Value(where(r.w, "ipam.ipaddress", {{"parent", ip_text(r.row["prefix"])}, {"vrf_id", r.row["vrf_id"].is_null() ? "null" : r.row["vrf_id"].dump()}})); });
        if (n == "get_child_prefixes") return method([](Row& r, Args&) { return Value(where(r.w, "ipam.prefix", {{"within", ip_text(r.row["prefix"])}, {"vrf_id", r.row["vrf_id"].is_null() ? "null" : r.row["vrf_id"].dump()}})); });
    }
    if (n == "save" || n == "delete" || n == "full_clean" || n == "clean" || n == "snapshot" || n == "sync" || n == "render") return Value(std::make_shared<Function>(n, [](Args&) { return Value(); }, std::string(e.model->class_name), true));
    if (n.starts_with("get_") && n.ends_with("_display")) {
        const std::string of = n.substr(4, n.size() - 12);
        if (const Field* f = find_field(*e.model, of); f && !f->choices.empty()) return method([f](Row& r, Args&) { const Json& raw = r.row[std::string(f->column)]; return raw.is_null() ? Value() : Value(Store::label(r.e, f->name, raw)); });
    }
    return {};
}

std::optional<Value> Row::attribute(const std::string& n) {
    if (n.starts_with('_')) return {};
    step(5);
    if (secret(e, n)) throw py::Error("SecurityError", "'" + n + "' is not available to templates.", 0, true);
    if (const Field* f = find_field(*e.model, n)) {
        const Json& raw = row.at(std::string(f->column));
        if (f->type != Type::ForeignKey && f->type != Type::OneToOne) return field_value(*f, raw);
        const Entry* t = w.s.cat.find(f->target);
        return t ? object_value(w, *t, raw.is_null() ? Json() : w.s.get(*t, raw)) : from_json(raw);
    }
    if (n.ends_with("_id") && row.contains(n)) return from_json(row[n]);
    if (auto v = special(n)) return v;
    for (const GenericFk& g : e.model->generic_fks)
        if (g.name == n) { const auto r = w.s.related(e, row, n); return r && !r->rows.empty() ? object_value(w, *r->entry, r->rows[0]) : Value(); }
    if (const auto link = find_link(w.s.cat, e, n); link && !hidden_model(w.s.cat.at(link->target))) return Value(related_rows(w, e, id(), *link));
    if (e.serializer >= 0) if (const Json full = w.out.full(e, row); full.contains(n)) return from_json(full[n]);
    return {};
}

}  // namespace

py::Value object_value(World& w, const Entry& e, const Json& row) { return row.is_null() ? Value() : Value(std::make_shared<Row>(w, e, row)); }
py::Value rows_value(World& w, const Entry& e, std::vector<Json> rows) {
    auto r = std::make_shared<Rows>(w, e);
    Json ids = Json::array();
    for (const Json& x : rows) ids.push_back(Store::id(e, x));
    r->tests.push_back({{{"id", ids}}}), r->found = std::move(rows);  // when narrowed further, from among these
    return Value(r);
}

void add_models(World& w, jinja::Context& context) {
    std::map<std::string, std::vector<std::pair<Value, Value>>> all;
    for (const auto& [key, e] : w.s.cat.entries())
        if (!hidden_model(e) && !e.model->has(JoinTable)) all[std::string(e.model->app)].emplace_back(Value(e.model->class_name), Value(std::make_shared<ModelClass>(w, e)));
    for (auto& [app, models] : all) context.emplace_back(app, dict(std::move(models)));
}

std::string environment_problem(const Json& given) {
    const Json params = parsed(given);
    if (!params.is_object()) return params.is_null() ? "" : "Environment parameters must be a JSON object.";
    static const std::set<std::string> known{"block_start_string", "block_end_string", "variable_start_string", "variable_end_string", "comment_start_string", "comment_end_string", "line_statement_prefix", "line_comment_prefix",
                                             "trim_blocks", "lstrip_blocks", "newline_sequence", "keep_trailing_newline", "autoescape", "undefined", "optimized", "auto_reload", "cache_size", "enable_async"};
    static const std::set<std::string> kinds{"jinja2.Undefined", "jinja2.ChainableUndefined", "jinja2.DebugUndefined", "jinja2.StrictUndefined"};
    for (const auto& [k, v] : params.items()) {
        if (k == "finalize") return "The \"finalize\" parameter is deprecated and may not be set on new or modified templates.";
        if (!known.contains(k)) return "\"" + k + "\" is not a permitted Jinja2 environment parameter.";
        if (k == "undefined" && (!v.is_string() || !kinds.contains(v.get<std::string>()))) return "Invalid value \"" + (v.is_string() ? v.get<std::string>() : v.dump()) + "\" for parameter \"undefined\". Allowed values are: jinja2.ChainableUndefined, jinja2.DebugUndefined, jinja2.StrictUndefined, jinja2.Undefined";
    }
    try { (void)jinja::options_from(params); } catch (const py::Error& why) { return why.what(); }
    return {};
}

std::string render_template(World& w, const Entry& e, const Json& tpl, jinja::Context context) {
    Json params = parsed(tpl.value("environment_params", Json()));
    if (!params.is_object()) params = Json::object();
    if (e.key == "extras.configtemplate") params["autoescape"] = false;
    jinja::Options o = jinja::options_from(params);
    o.debug = tpl.value("debug", Json(0)) == 1;
    o.filters["env"] = [](jinja::Engine&, const Value&, Args&) { return Value(); };  // the server's environment is nobody's business
    if (!tpl["data_file_id"].is_null()) {
        const Json file = w.s.get(w.s.cat.at("core.datafile"), tpl["data_file_id"]);
        if (!file.is_null()) o.name = file["path"], o.load = [&w, source = file["source_id"]](const std::string& path) -> std::optional<std::string> {
            const Json data = w.s.db.scalar("SELECT data FROM core_datafile WHERE source_id = ?1 AND path = ?2", {source, path});
            if (!data.is_binary()) return {};
            return std::string(data.get_binary().begin(), data.get_binary().end());
        };
    }
    jinja::Context all;
    add_models(w, all);
    for (auto& [k, v] : context) { std::erase_if(all, [&](const auto& p) { return p.first == k; }); all.emplace_back(k, std::move(v)); }
    return replace(jinja::render(tpl["template_code"], all, o), "\r\n", "\n");
}
std::string error_of(const py::Error& why, const Json& tpl) { return jinja::error_text(why, tpl.value("debug", Json(0)) == 1); }

Json config_template_of(Store& s, const Entry& e, const Json& row) {
    const Entry& t = s.cat.at("extras.configtemplate");
    if (!row["config_template_id"].is_null()) return s.get(t, row["config_template_id"]);
    for (const auto& [column, key] : {std::pair{"role_id", "dcim.devicerole"}, {"platform_id", "dcim.platform"}})
        if (!row[column].is_null()) if (const Json of = s.get(s.cat.at(key), row[column]); !of["config_template_id"].is_null()) return s.get(t, of["config_template_id"]);
    (void)e;
    return nullptr;
}
Json config_context_of(World& w, const Entry& e, const Json& row) { return w.out.config_context(e, row); }

}  // namespace nbx
