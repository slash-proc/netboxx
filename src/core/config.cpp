#include "core/config.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <stdexcept>

namespace nbx {

std::span<const Param> params() {
    using enum Param::Kind;
    static constexpr std::array all{
        Param{"RACK_ELEVATION_DEFAULT_UNIT_HEIGHT", "Unit height", "Rack elevations", Number, "22", "Pixels per rack unit"},
        Param{"RACK_ELEVATION_DEFAULT_UNIT_WIDTH", "Unit width", "Rack elevations", Number, "220", "Pixels"},
        Param{"POWERFEED_DEFAULT_VOLTAGE", "Voltage", "Power feeds", Number, "120", "For new feeds"},
        Param{"POWERFEED_DEFAULT_AMPERAGE", "Amperage", "Power feeds", Number, "15", "For new feeds"},
        Param{"POWERFEED_DEFAULT_MAX_UTILIZATION", "Max utilization", "Power feeds", Number, "80", "Percent, for new feeds"},
        Param{"ENFORCE_GLOBAL_UNIQUE", "Unique addresses in the global table", "IPAM", Flag, "true", ""},
        Param{"PREFER_IPV4", "Prefer IPv4", "IPAM", Flag, "false", "When a device has both"},
        Param{"ALLOWED_URL_SCHEMES", "Allowed URL schemes", "Security", Words,
              R"(["file","ftp","ftps","http","https","irc","mailto","sftp","ssh","tel","telnet","tftp","vnc","xmpp"])", "Separated by commas"},
        Param{"BANNER_LOGIN", "On the login page", "Banners", Text, "\"\"", ""},
        Param{"BANNER_MAINTENANCE", "During maintenance", "Banners", Text, "\"NetBox is currently in maintenance mode. Functionality may be limited.\"", ""},
        Param{"BANNER_TOP", "Top of every page", "Banners", Text, "\"\"", ""},
        Param{"BANNER_BOTTOM", "Bottom of every page", "Banners", Text, "\"\"", ""},
        Param{"PAGINATE_COUNT", "Rows per page", "Pages", Number, "50", ""},
        Param{"MAX_PAGE_SIZE", "Most rows per page", "Pages", Number, "1000", "0 for no limit"},
        Param{"CUSTOM_VALIDATORS", "Validation rules", "Rules", Object, "{}", "JSON, by object type"},
        Param{"PROTECTION_RULES", "Protection rules", "Rules", Object, "{}", "JSON, by object type"},
        Param{"DEFAULT_USER_PREFERENCES", "Default preferences", "Users", Object, "{}", "JSON"},
        Param{"MAINTENANCE_MODE", "Maintenance mode", "Other", Flag, "false", "Makes everything but this page read-only"},
        Param{"COPILOT_ENABLED", "Copilot", "Other", Flag, "true", "Kept for compatibility"},
        Param{"GRAPHQL_ENABLED", "GraphQL", "Other", Flag, "true", "Kept for compatibility"},
        Param{"CHANGELOG_RETENTION", "Keep changes", "Other", Number, "90", "Days; 0 keeps them forever"},
        Param{"CHANGELOG_RETAIN_CREATE_LAST_UPDATE", "Always keep creation and last update", "Other", Flag, "false", ""},
        Param{"JOB_RETENTION", "Keep job results", "Other", Number, "90", "Days; 0 keeps them forever"},
        Param{"MAPS_URL", "Map address", "Other", Text, "\"https://maps.google.com/?q=\"", "Prefix for coordinates"},
    };
    return all;
}

Config::Config(Json data) : values_(Json::object()) {
    for (const Param& p : params()) {
        const std::string name(p.name);
        values_[name] = data.is_object() && data.contains(name) ? data[name] : Json::parse(p.default_json);
    }
}

Config Config::load(Db& db) {
    const Json data = db.scalar("SELECT data FROM core_configrevision ORDER BY active DESC, created DESC LIMIT 1");
    return data.is_string() ? Config(Json::parse(data.get_ref<const std::string&>())) : Config();
}

Json config_errors(const Json& data) {
    Json errors = Json::object();
    for (const auto& [name, v] : data.items()) {
        const Param* p = nullptr;
        for (const Param& x : params())
            if (x.name == name) p = &x;
        if (!p) {
            errors[name] = "There is no such setting.";
            continue;
        }
        const auto wrong = [&](const char* why) { errors[name] = why; };
        switch (p->kind) {
            case Param::Number:
                if (!v.is_number_integer()) wrong("Enter a whole number.");
                else if (name == "POWERFEED_DEFAULT_VOLTAGE" ? std::abs(v.get<std::int64_t>()) > 32767 : v < 0) wrong("This number is out of range.");
                else if ((name == "PAGINATE_COUNT" || name.starts_with("RACK_")) && v < 1) wrong("Enter 1 or more.");
                else if (name == "POWERFEED_DEFAULT_MAX_UTILIZATION" && (v < 1 || v > 100)) wrong("Enter a percentage from 1 to 100.");
                else if (v > 2147483647) wrong("This number is too large.");
                break;
            case Param::Flag: if (!v.is_boolean()) wrong("Choose yes or no."); break;
            case Param::Text: if (!v.is_string()) wrong("Enter text."); break;
            case Param::Words:
                if (!v.is_array() || std::ranges::any_of(v, [](const Json& x) { return !x.is_string(); })) wrong("Enter words separated by commas.");
                break;
            case Param::Object: if (!v.is_object()) wrong("Enter a JSON object, such as {}."); break;
        }
    }
    return errors;
}

void activate_revision(Db& db, std::int64_t id) {
    if (db.scalar("SELECT 1 FROM core_configrevision WHERE id = ?1", {id}).is_null()) throw std::runtime_error("no such revision");
    Transaction t(db);
    db.query("UPDATE core_configrevision SET active = 0 WHERE active = 1");
    db.query("UPDATE core_configrevision SET active = 1 WHERE id = ?1", {id});
    t.commit();
}

std::int64_t create_revision(Db& db, const Json& data, const std::string& comment) {
    Transaction t(db);
    const auto id = db.insert("core_configrevision", {{"created", now_text()}, {"comment", comment}, {"data", data.dump()}, {"active", 0}});
    activate_revision(db, id);
    t.commit();
    return id;
}

}  // namespace nbx
