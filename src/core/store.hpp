// Request-scoped access to objects on behalf of one user: cached rows, names ("display"), relations and counts.
#pragma once
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "core/auth.hpp"
#include "core/config.hpp"

namespace nbx {

class Store {
public:
    Store(const Catalog& cat, Db& db, const User& viewer = User::system(), Config config = {}) : cat(cat), db(db), viewer(viewer), config(std::move(config)) {}

    const Json& get(const Entry& e, const Json& id);  // null when missing; what the viewer may see is not considered
    Query visible(const Entry& e, string_view action = "view") const;           // only objects the viewer may act on
    Json allowed(const Entry& e, const Json& id, string_view action = "view");  // null unless the viewer may
    void forget(const Entry& e, const Json& id) { cache_.erase({&e, id.get<std::int64_t>()}); }  // after changing a row
    void forget() { cache_.clear(); }
    std::string display(const Entry& e, const Json& row);
    std::string display(const Entry& e, const Json& row, string_view relation);  // name of a related object, or ""

    struct Related { const Entry* entry; std::vector<Json> rows; };
    std::optional<Related> related(const Entry& e, const Json& row, string_view relation, std::int64_t limit = -1);
    std::optional<std::int64_t> count(const Entry& e, const Json& row, string_view relation);
    std::optional<std::string> count_relation(const Entry& e, string_view column);  // "<thing>_count": the relation it counts
    std::map<std::string, std::int64_t> counts(const Entry& e, const std::vector<Json>& rows, string_view relation);  // all rows in one query, keyed by id text
    std::map<std::string, std::int64_t> direct_counts(const Entry& e, const std::vector<Json>& rows, string_view relation);  // the same without the subtrees

    static Json value(const Field& f, const Json& raw);                       // as the REST API shows it
    static std::string label(const Entry& e, string_view field, const Json& raw);  // choice label, or the value
    static Json id(const Entry& e, const Json& row) { return row.at(std::string(e.pk->column)); }

    const Catalog& cat;
    Db& db;
    const User& viewer;
    const Config config;

private:
    std::map<std::pair<const Entry*, std::int64_t>, Json> cache_;
};

std::string ip_range_text(const Json& first, const Json& last);

}  // namespace nbx
