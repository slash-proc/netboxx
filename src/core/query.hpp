// Turns NetBox filter names and orderings into SQL. Relations become IN (subquery), so rows never multiply.
#pragma once
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "core/catalog.hpp"

namespace nbx {

// One step across a relation, from any side: foreign key, many-to-many, reverse or generic.
struct Link {
    std::string target;
    enum Kind { Forward, Reverse, Through } kind;
    std::string column{};                   // Forward: our column. Reverse: their column pointing at us.
    std::string table{}, near{}, far{};     // Through: join table and its two columns
    std::string extra{};                    // extra condition on the target (Reverse) or join (Through) alias "l"
};
std::optional<Link> find_link(const Catalog&, const Entry&, string_view name);
std::optional<Link> generic_link(const Catalog&, const Entry&, string_view name);
std::string time_value(const std::string& text, bool date_only = false);  // these as stored; they throw BadRequest
std::string uuid_value(std::string text);
const std::string& regex_value(const std::string& text);  // unchanged
std::int64_t duration_value(const std::string& text);

class Query {
public:
    using Args = std::vector<std::pair<std::string, std::string>>;

    Query(const Catalog& cat, const Entry& entry) : cat_(cat), entry_(entry) {}
    void seen_by(Db& db, std::int64_t user, bool everything) { db_ = &db, viewer_ = user, everything_ = everything; }  // for filters that look up values or depend on the viewer
    void filter(const Args& args);                      // throws BadRequest on unknown or unsupported filters
    std::string match(const Json& constraints, std::int64_t user);  // SQL for a permission's {"site__name": ...}
    void related_to(const Entry& owner, const Json& id, const Link& link);
    void where(const std::string& sql) { where_.push_back(sql); }
    std::string param(Json value) { params_.push_back(std::move(value)); return "?" + std::to_string(params_.size()); }
    void order(const std::string& comma_separated);
    void table_order();  // a list page without a sort: a device component's table orders by device, then name, as NetBox's table does

    std::string sql(const std::string& columns) const { return "SELECT " + columns + " FROM \"" + std::string(entry_.model->table) + "\" o" + sql_where(); }
    const Params& params() const { return params_; }
    std::int64_t count(Db& db) const;
    std::vector<Json> rows(Db& db, std::int64_t limit = -1, std::int64_t offset = 0) const;
    std::vector<Json> select(Db& db, const std::string& columns, const std::string& joins = {}, const std::string& tail = {}) const;  // our table is "o"

private:
    struct Rule { std::string path, lookup; bool tree = false, content_type = false; };
    std::string condition(const Entry& e, const std::string& alias, string_view path, const Rule& rule,
                          const std::vector<std::string>& values);
    std::string leaf(const Field& f, const std::string& column, const Rule& rule, const std::vector<std::string>& values);
    std::string member(const Entry& e, const std::string& alias, const Link& link, const std::string& t, const std::string& inner) const;
    std::string match(const Entry& e, const std::string& alias, const Json& constraints, std::int64_t user);

    // filters.cpp
    using Values = std::vector<std::string>;
    std::string search(const std::string& text);
    std::string special(const std::string& name, const std::string& method, const Values& values, const std::map<std::string, Values>& all);
    std::string custom_field(const std::string& filter, const Values& values);
    std::string attribute(const std::string& filter, const std::string& value);
    Args with_saved(const Args& args);
    std::pair<const Entry*, const Field*> end_of(const std::string& path) const;
    void must_exist(const Entry& target, string_view field, const std::string& value);
    std::int64_t type(string_view key) const;
    std::string list(const Values& values, bool numbers = false);
    std::string around(const std::string& column, const Json& ip, bool or_equal);
    std::string inside(const std::string& column, const Json& net);
    std::string chassis_interfaces(const std::string& devices, bool only_master) const;
    std::string vlans_at(const std::string& site, const std::map<std::string, std::string>& scopes) const;
    std::string vlans_for(const std::string& name, const std::string& value);
    std::string port_mapping(const std::map<std::string, Values>& tests);

    void order_terms(const Entry& e, const std::string& alias, string_view path, bool desc, int depth,
                     const std::string& wrap, std::vector<std::string>& out) const;
    std::string sql_where() const;

    const Catalog& cat_;
    const Entry& entry_;
    Db* db_ = nullptr;
    std::int64_t viewer_ = 0;
    bool everything_ = false;
    std::vector<std::string> where_, order_;
    Params params_;
    int aliases_ = 0;
};

}  // namespace nbx
