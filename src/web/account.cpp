#include <algorithm>

#include "core/preferences.hpp"
#include "core/settings.hpp"
#include "web/history.hpp"
#include "web/personal.hpp"

namespace nbx {
namespace {

struct Choices { const char *name, *label; std::vector<std::pair<std::string, std::string>> options; };
const std::vector<Choices> all_choices{
    {"ui.color_mode", "Light or dark", {{"light", "Light"}, {"dark", "Dark"}}},
    {"pagination.per_page", "Rows per page", {{"25", "25"}, {"50", "50"}, {"100", "100"}, {"250", "250"}, {"500", "500"}, {"1000", "1000"}}},
    {"pagination.placement", "Page links", {{"bottom", "Below tables"}, {"top", "Above tables"}, {"both", "Above and below"}}},
    {"ui.tables.striping", "Striped rows", {{"true", "On"}, {"", "Off"}}},
    {"csv_delimiter", "CSV separator", {{"comma", "Comma"}, {"semicolon", "Semicolon"}, {"pipe", "Pipe"}, {"tab", "Tab"}}},
};

std::string as_text(const Json& v) { return v.is_string() ? v.get<std::string>() : v.is_null() ? "" : v.dump(); }

void remember_theme(Visit& v, const std::string& theme) {  // for the page to sign in
    v.res.set_header("Set-Cookie", theme_cookie() + "=" + theme + "; Path=/; HttpOnly; SameSite=Lax; Max-Age=" + (theme.empty() ? "0" : "31536000"));
}

// The button at the top. From a script, or as a plain form that leads back to where it was pressed.
void theme_page(Visit& v) {
    const std::string theme = v.arg("theme");
    if (!v.posted) return v.go("/user/preferences/");
    if (theme != "light" && theme != "dark") return v.message(400, "Not saved", "Light or dark.");
    if (v.store.viewer.id) {
        Transaction t(v.store.db);
        set_preference(v.store, "ui.color_mode", theme);
        t.commit();
    }
    remember_theme(v, theme);
    if (v.req.has_param("back")) return v.go(safe_next(v.arg("back")));
    v.res.status = 204;
}

void preferences_page(Visit& v) {
    if (v.posted) {
        Transaction t(v.store.db);
        for (const Choices& c : all_choices) {
            if (!v.req.has_param(c.name)) continue;
            const std::string value = v.arg(c.name);
            if (std::ranges::none_of(c.options, [&](const auto& o) { return o.first == value; }) && value != "default") return v.message(400, "Not saved", "One of the choices does not exist.");
            set_preference(v.store, c.name, value == "default" ? Json() : all_digits(value) ? Json(std::stoi(value)) : Json(value));
        }
        const Json tables = lookup(preferences(v.store), "tables");
        for (const auto& [k, name] : v.req.params)
            if (k == "clear" && tables.is_object() && tables.contains(name) && !name.contains('.')) set_preference(v.store, "tables." + name, nullptr);
        t.commit();
        if (v.req.has_param("ui.color_mode")) remember_theme(v, as_text(preference(v.store, "ui.color_mode")));
        return v.go("/user/preferences/");
    }
    const Json mine = preferences(v.store);
    Json rows = Json::array(), tables = Json::array();
    for (const Choices& c : all_choices) {
        const Json own = lookup(mine, c.name);
        const std::string now = own.is_null() ? "default" : as_text(own);
        Json options = Json::array();
        options.push_back({{"value", "default"}, {"label", "Default"}, {"on", now == "default"}});
        for (const auto& [value, label] : c.options) options.push_back({{"value", value}, {"label", label}, {"on", value == now}});
        rows.push_back({{"name", c.name}, {"label", c.label}, {"options", options}});
    }
    if (const Json saved = lookup(mine, "tables"); saved.is_object())
        for (const auto& [name, layout] : saved.items()) {
            std::string label = name.ends_with("Table") ? name.substr(0, name.size() - 5) : name;
            for (size_t i = 1; i < label.size(); ++i)  // DeviceType -> Device Type
                if (std::isupper(static_cast<unsigned char>(label[i])) && std::islower(static_cast<unsigned char>(label[i - 1]))) label.insert(i++, " ");
            tables.push_back({{"name", name}, {"label", label}});
        }
    v.data["preferences"] = {{"choices", rows}, {"tables", tables}};
    account_page(v, 200, "/user/preferences/", "account_preferences.html");
}

// People manage their own tokens without needing a permission for it.
void token_change(Visit& v, const std::string& rest) {
    const Entry& tokens = v.store.cat.at("users.token");
    Store all(v.store.cat, v.store.db, User::system(), v.store.config);
    const bool adding = rest == "add/";
    const std::string number = rest.substr(0, rest.find('/')), action = adding ? "edit/" : rest.substr(std::min(number.size() + 1, rest.size()));
    const Json row = !adding && all_digits(number) ? all.get(tokens, std::stoll(number)) : Json();
    if (!adding && (row.is_null() || row["user_id"] != v.session.user)) return v.not_found();
    if (action.empty()) return v.go("/user/api-tokens/" + number + "/edit/");
    if (action != "edit/" && action != "delete/") return v.not_found();  // a GET of the delete page shows the token, as NetBox's confirmation does
    Json errors{{"description", ""}, {"expires", ""}, {"allowed_ips", ""}};  // the template reads each one
    if (v.posted) {
        Writer w(all, {v.store.viewer, new_request_id(), "", v.req.path, v.req.method});
        w.peppers = &v.peppers;
        Transaction t(v.store.db);
        try {
            if (action == "delete/") {
                w.remove(tokens, row["id"]);
                w.commit(t);
                return v.go("/user/api-tokens/");
            }
            Json in{{"description", v.arg("description")}, {"write_enabled", v.req.has_param("write_enabled")}, {"expires", nullptr}, {"allowed_ips", Json::array()}};
            if (const std::string until = v.arg("expires"); !until.empty()) in["expires"] = until.size() == 10 ? until + "T00:00" : until;
            std::string from = v.arg("allowed_ips"), one;
            for (const char c : from + ",") {
                if (c != ',' && !std::isspace(static_cast<unsigned char>(c))) { one += c; continue; }
                if (!one.empty()) in["allowed_ips"].push_back(one), one.clear();
            }
            if (adding) in["user"] = v.session.user;
            else in["enabled"] = v.req.has_param("enabled");
            const std::int64_t id = adding ? w.create(tokens, in) : row["id"].get<std::int64_t>();
            if (!adding) w.update(tokens, id, in, true);
            w.commit(t);
            if (!adding) return v.go("/user/api-tokens/");
            return token_page(v, "nbt_" + v.store.db.scalar("SELECT key FROM users_token WHERE id = ?1", {id}).get<std::string>() + "." + w.token_secrets.at(id));
        } catch (const Rejected& why) {
            v.store.forget();
            bool named = false;
            for (const char* f : {"description", "expires", "allowed_ips"})
                if (why.body.contains(f)) errors[f] = first_error({{f, why.body[f]}}), named = true;
            if (!named) errors["description"] = first_error(why.body);
        }
    }
    std::string from;
    if (!adding && row["allowed_ips"].is_string())
        for (const Json& x : Json::parse(row["allowed_ips"].get<std::string>())) from += (from.empty() ? "" : ", ") + as_text(x);
    const auto say = [&](const char* name, const std::string& stored) { return v.posted ? v.arg(name) : stored; };
    v.data["token"] = {{"adding", adding}, {"name", adding ? "New token" : all.display(tokens, row)}, {"action", "/user/api-tokens/" + rest},
                       {"description", say("description", adding ? "" : row["description"])}, {"expires", say("expires", adding || !row["expires"].is_string() ? "" : row["expires"].get<std::string>().substr(0, 16))}, {"allowed_ips", say("allowed_ips", from)},
                       {"enabled", v.posted ? v.req.has_param("enabled") : !adding && row["enabled"] == 1}, {"write", v.posted ? v.req.has_param("write_enabled") : !adding && row["write_enabled"] == 1}, {"errors", errors},
                       {"remove", adding ? "" : "/user/api-tokens/" + number + "/delete/"}};
    account_page(v, v.posted ? 400 : 200, "/user/api-tokens/", "account_token.html");
}

}  // namespace

// Accounts from LDAP or another outside source have no local password (the stored one starts with "!"), so none is changed here.
bool has_local_password(Visit& v) {
    return v.store.db.scalar("SELECT substr(password, 1, 1) <> '!' FROM users_user WHERE id = ?1", {v.store.viewer.id}) == 1;
}

void account_page(Visit& v, int status, const std::string& tab, const std::string& name) {
    Json tabs = Json::array();
    for (const auto& [href, label] : {std::pair{"/user/profile/", "Profile"}, {"/user/bookmarks/", "Bookmarks"}, {"/user/notifications/", "Notifications"}, {"/user/subscriptions/", "Subscriptions"}, {"/user/preferences/", "Preferences"},
                                      {"/user/password/", "Password"}, {"/user/api-tokens/", "API tokens"}}) {
        if (std::string(href) == "/user/password/" && !has_local_password(v)) continue;
        tabs.push_back({{"href", href}, {"label", label}, {"active", tab == href}});
    }
    v.data["account"] = {{"name", v.store.viewer.full_name}, {"tabs", tabs}};
    v.show(status, name, "Account");
}

void password_page(Visit& v, const Json& errors) {
    v.data["profile"] = profile_page(v.store, errors, "");
    account_page(v, errors.is_null() ? 200 : 400, "/user/password/", "account_password.html");
}

void token_page(Visit& v, const std::string& secret) {
    v.data["profile"] = profile_page(v.store, nullptr, secret);
    account_page(v, 200, "/user/api-tokens/", "account_tokens.html");
}

bool account(Visit& v) {
    const std::string rest = v.req.path.substr(6);
    if (rest == "preferences/") return preferences_page(v), true;
    if (rest == "theme/") return theme_page(v), true;
    if (rest.starts_with("api-tokens/") && rest.size() > 11) return token_change(v, rest.substr(11)), true;
    if (v.posted) return false;
    if (rest == "password/" && !has_local_password(v)) return v.not_found(), true;
    if (rest == "password/") return password_page(v, nullptr), true;
    if (rest == "api-tokens/") return token_page(v, ""), true;
    if (!rest.empty() && rest != "profile/") return v.not_found(), true;
    v.data["profile"] = profile_page(v.store, nullptr, "");
    return account_page(v, 200, "/user/profile/", "account_profile.html"), true;
}

std::string theme_cookie() { return "netbox_cxx_theme_" + std::to_string(settings().port); }

}  // namespace nbx
