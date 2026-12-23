#include "core/preferences.hpp"

#include <algorithm>

namespace nbx {

Json lookup(const Json& data, std::string_view name) {
    const Json* at = &data;
    for (;;) {
        const auto dot = name.find('.');
        if (!at->is_object()) return nullptr;
        const auto found = at->find(std::string(name.substr(0, dot)));
        if (found == at->end()) return nullptr;
        at = &*found;
        if (dot == name.npos) return *at;
        name.remove_prefix(dot + 1);
    }
}

Json preferences(Store& s) {
    const auto rows = s.db.query("SELECT data FROM users_userconfig WHERE user_id = ?1", {s.viewer.id});
    Json data = rows.empty() ? Json::object() : Json::parse(rows[0]["data"].get<std::string>(), nullptr, false);
    return data.is_object() ? data : Json::object();
}

Json preference(Store& s, std::string_view name, Json otherwise) {
    if (Json own = lookup(preferences(s), name); !own.is_null()) return own;
    if (Json common = lookup(s.config.at("DEFAULT_USER_PREFERENCES"), name); !common.is_null()) return common;
    return otherwise;
}

bool set_preference(Store& s, std::string_view name, const Json& value) {
    Json data = preferences(s);
    Json* at = &data;
    for (auto dot = name.find('.'); dot != name.npos; dot = name.find('.')) {
        const std::string key(name.substr(0, dot));
        if (!at->contains(key)) {
            if (value.is_null()) return true;
            (*at)[key] = Json::object();
        }
        at = &(*at)[key];
        if (!at->is_object()) return false;
        name.remove_prefix(dot + 1);
    }
    const std::string key(name);
    if (value.is_null()) at->erase(key);
    else if (at->contains(key) && (*at)[key].is_object()) {
        if (!value.is_object()) return false;
        (*at)[key].update(value);
    } else (*at)[key] = value;
    s.db.query("INSERT INTO users_userconfig (user_id, data) VALUES (?1, ?2) ON CONFLICT (user_id) DO UPDATE SET data = excluded.data", {s.viewer.id, data.dump()});
    return true;
}

int page_size(Store& s, const Query::Args& args, int otherwise) {
    for (const auto& [k, v] : args)
        if (k == "per_page" && !v.empty() && v.size() < 5 && v.find_first_not_of("0123456789") == std::string::npos) return std::clamp(std::stoi(v), 1, 1000);
    const int fallback = otherwise > 0 ? otherwise : int(s.config.number("PAGINATE_COUNT"));
    const Json own = preference(s, "pagination.per_page", fallback);
    return own.is_number_integer() ? std::clamp(own.get<int>(), 1, 1000) : fallback;
}

}  // namespace nbx
