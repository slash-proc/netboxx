// Settings kept in the database, using NetBox's scheme: every change is a new ConfigRevision, one of which is active.
// A revision only stores what differs from the defaults.
#pragma once
#include <span>
#include <string>

#include "core/db.hpp"

namespace nbx {

struct Param {
    enum Kind { Number, Flag, Text, Words, Object };
    string_view name, label, section;
    Kind kind;
    string_view default_json, help;
};
std::span<const Param> params();

class Config {
public:
    Config() : Config(Json::object()) {}
    explicit Config(Json data);
    static Config load(Db& db);  // the active revision, else the latest, else defaults

    const Json& at(string_view name) const { return values_.at(std::string(name)); }
    bool flag(string_view name) const { return at(name) == true; }
    std::int64_t number(string_view name) const { return at(name).get<std::int64_t>(); }
    std::string text(string_view name) const { return at(name).is_string() ? at(name).get<std::string>() : ""; }
    const Json& values() const { return values_; }

private:
    Json values_;
};

// Checks a complete set of settings; returns {parameter: message} for those that are wrong.
Json config_errors(const Json& data);
std::int64_t create_revision(Db& db, const Json& data, const std::string& comment);  // and makes it active
void activate_revision(Db& db, std::int64_t id);

}  // namespace nbx
