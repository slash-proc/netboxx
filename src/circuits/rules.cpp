#include "core/rules.hpp"

namespace nbx {
namespace {

// Circuits remember their two ends.
void link_ends(Writer& w, Object& o) {
    const auto set = [&](const Json& circuit, std::string side, const Json& value) {
        std::ranges::transform(side, side.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        const std::string column = "termination_" + side + "_id";
        Object c = w.load(w.s.cat.at("circuits.circuit"), circuit);
        if (value.is_null() && c[column.c_str()] != o.id()) return;
        c[column.c_str()] = value;
        w.save(c);
    };
    if (!o.changed("circuit_id") && !o.changed("term_side")) return;
    if (!o.adding()) set(o.old("circuit_id"), o.old("term_side"), nullptr);
    set(o["circuit_id"], o["term_side"], o.id());
}

std::string title(string_view label) {
    std::string out(label);
    for (size_t i = 0; i < out.size(); ++i)
        if (!i || out[i - 1] == ' ') out[i] = char(std::toupper(out[i]));
    return out;
}

}  // namespace

void circuit_rules(RuleMap& m) {
    m["circuits.circuit"].clean = [](Writer& w, Object& o) {
        if (!o["provider_account_id"].is_null() && w.get("circuits.provideraccount", o["provider_account_id"])["provider_id"] != o["provider_id"])
            invalid("provider_account", "The assigned account must belong to the assigned provider.");
    };
    m["circuits.virtualcircuit"].clean = [](Writer& w, Object& o) {
        if (o["provider_account_id"].is_null()) return;
        const Json owner = w.get("circuits.provideraccount", o["provider_account_id"])["provider_id"];
        if (w.get("circuits.providernetwork", o["provider_network_id"])["provider_id"] != owner)
            invalid("provider_account", "The assigned account must belong to the provider of the assigned network.");
    };
    m["circuits.virtualcircuittermination"].clean = [](Writer& w, Object& o) {
        const Json type = w.get("dcim.interface", o["interface_id"])["type"];
        if (type != "virtual" && type != "bridge" && type != "lag") invalid(all_fields, "Virtual circuits may be terminated only to virtual interfaces.");
    };
    Rules& end = m["circuits.circuittermination"];
    end.clean = [](Writer& w, Object& o) {
        const Entry* e = o["termination_type_id"].is_null() ? nullptr : w.s.cat.by_content_type(o["termination_type_id"]);
        if (e && o["termination_id"].is_null()) invalid(all_fields, "Please select a " + title(e->model->label) + ".");
        if (!e || w.s.get(*e, o["termination_id"]).is_null()) invalid(all_fields, "A circuit termination must attach to a terminating object.");
    };
    end.before_save = [](Writer& w, Object& o) {
        const Entry& e = *w.s.cat.by_content_type(o["termination_type_id"]);
        cache_scope(w, o, "termination_type_id", "termination_id");
        o["_provider_network_id"] = e.key == "circuits.providernetwork" ? o["termination_id"] : Json();
    };
    end.after_save = link_ends;
}

}  // namespace nbx
