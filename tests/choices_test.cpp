// Choice sets: NetBox's built-in lists (IATA, ISO 3166, UN/LOCODE), the choices endpoint, and checks of select fields.
#include "bench.hpp"
#include "web/api.hpp"

int main(int, char** argv) {
    try {
        Bench b(argv[1]);
        const auto add = [&](const char* key, const Json& in) {
            const Json id = b.add(key, in);
            yes(id.is_number(), std::string("create ") + key + ": " + id.dump());
            return id;
        };
        const auto call = [&](const std::string& path, Query::Args args = {}) {
            b.act_as(b.store->viewer);
            return handle_api(*b.store, b.peppers, {.method = "GET", .path = path, .body = "", .base = "http://x", .args = args, .if_match = "", .may_write = true});
        };

        // The built-in lists as NetBox has them
        same(b.cat_->builtin("ISO_3166").choices.size(), size_t(249), "country codes");
        same(b.cat_->builtin("IATA").choices.size(), size_t(9765), "airport codes");
        same(b.cat_->builtin("UN_LOCODE").choices.size(), size_t(111553), "location codes");
        same(b.cat_->builtin("nothing").choices.size(), size_t(0), "an unknown list is empty");
        // A set of its own, and one built on a list
        const Json letters = add("extras.customfieldchoiceset", {{"name", "letters"}, {"extra_choices", Json::array({Json::array({"x", "Ex"}), Json::array({"y", "Why"})})}});
        const Json countries = add("extras.customfieldchoiceset", {{"name", "countries"}, {"base_choices", "ISO_3166"}, {"extra_choices", Json::array()}});
        const Json both = add("extras.customfieldchoiceset", {{"name", "both"}, {"base_choices", "ISO_3166"}, {"extra_choices", Json::array({Json::array({"ZZ", "Elsewhere"})})}});
        same(b.cat_->choice_label(b.row("extras.customfieldchoiceset", countries), "FR"), std::optional<std::string>("FR (France)"), "a label from the list");
        same(b.cat_->choice_label(b.row("extras.customfieldchoiceset", both), "ZZ"), std::optional<std::string>("Elsewhere"), "an extra choice after the list");
        same(b.cat_->choice_label(b.row("extras.customfieldchoiceset", letters), "FR").has_value(), false, "not in another set");
        // The choices endpoint: all, filtered by q, and paged
        const std::string base = "/api/extras/custom-field-choice-sets/";
        const Reply all = call(base + std::to_string(both.get<std::int64_t>()) + "/choices/", {{"limit", "5"}});
        same(all.status, 200, "the choices are listed");
        same(Json{all.status, all.body.at("count"), all.body.at("results").size(), all.body.at("results").at(4).at("id")}, Json{200, 250, 5, "AI"}, "the list, then the extra one; paged");
        same(call(base + std::to_string(both.get<std::int64_t>()) + "/choices/", {{"q", "elsewhere"}}).body["results"][0], Json{{"id", "ZZ"}, {"display", "Elsewhere"}}, "found by label");
        same(call(base + std::to_string(both.get<std::int64_t>()) + "/choices/", {{"offset", "249"}}).body["results"].size(), size_t(1), "the last page");
        same(call(base + std::to_string(letters.get<std::int64_t>()) + "/choices/", {{"q", "W"}}).body["results"].size(), size_t(1), "q is not case-sensitive");
        same(call(base + "999/choices/").body, Json{{"detail", "Not found."}}, "no such set");
        // Select fields check their values against the list
        const Json site_field = add("extras.customfield", {{"name", "country"}, {"type", "select"}, {"object_types", {"dcim.site"}}, {"choice_set", countries}});
        yes(site_field.is_number(), "a field on sites");
        const Json good = add("dcim.site", {{"name", "Paris"}, {"slug", "paris"}, {"custom_fields", {{"country", "FR"}}}});
        const Json bad = b.add("dcim.site", {{"name", "Nowhere"}, {"slug", "nowhere"}, {"custom_fields", {{"country", "ZZ"}}}});
        yes(good.is_number(), "a country from the list");
        same(bad.at("status"), 400, "a code that is not in the list");
        same(bad.at("body").at("__all__").dump().contains("Invalid choice (ZZ)"), true, "says which choice was refused");
        // Colors are given to values the set has, its built-in list included
        const auto colored = [&](const Json& set, Json colors) {
            const Json out = b.change("extras.customfieldchoiceset", set, {{"choice_colors", colors}});
            return out.is_null() ? std::string() : out.at("body").at("choice_colors").dump();
        };
        same(colored(countries, {{"FR", "red"}}), std::string(), "a color for a value of the list");
        same(colored(both, {{"ZZ", "blue"}, {"DE", "teal"}}), std::string(), "and for an extra one");
        yes(colored(countries, {{"XX", "red"}}).contains("Invalid value(s): XX."), "a list's set still refuses a value it does not have");
    } catch (const std::exception& e) {
        std::println(stderr, "STOPPED: {}", e.what());
        ++failures;
    }
    return report();
}
