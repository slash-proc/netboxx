#include "core/ldap_sign_in.hpp"

#include <algorithm>
#include <cctype>
#include <print>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "core/ldap.hpp"
#include "core/outside.hpp"
#include "core/settings.hpp"

namespace nbx {
namespace {
std::string lower(std::string text) {
    for (char& c : text) c = char(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

std::string trim(const std::string& text) {
    const size_t a = text.find_first_not_of(" \t"), b = text.find_last_not_of(" \t");
    return a == std::string::npos ? "" : text.substr(a, b - a + 1);
}

std::string printable(std::string text) {
    for (char& c : text)
        if (static_cast<unsigned char>(c) < 32 || c == 127) c = '?';
    return text;
}

// "first_name=givenName, last_name=sn": our name and the LDAP attribute.
std::vector<std::pair<std::string, std::string>> attribute_pairs(const std::string& text) {
    std::vector<std::pair<std::string, std::string>> out;
    for (size_t at = 0; at < text.size();) {
        const size_t cut = std::min(text.find(',', at), text.size());
        const std::string item = text.substr(at, cut - at);
        at = cut + 1;
        const size_t eq = item.find('=');
        if (eq != std::string::npos) out.emplace_back(trim(item.substr(0, eq)), trim(item.substr(eq + 1)));
    }
    return out;
}

std::string first(const ldap::Entry& e, const std::string& attribute) {
    const auto it = e.attributes.find(lower(attribute));
    return it == e.attributes.end() || it->second.empty() ? "" : it->second[0];
}

ldap::Options options() {
    const Settings& s = settings();
    return {s.ldap_uri, s.ldap_start_tls, s.ldap_ca_file, s.ldap_ignore_certificate, s.ldap_allow_plain};
}

// Groups in groups: one search per level, from the entry upwards, as django-auth-ldap does; it works with every server. Rings end by themselves.
std::vector<std::string> nested_groups(ldap::Connection& c, const std::string& base, const std::string& dn) {
    constexpr size_t together = 50, most = 5000;
    std::vector<std::string> out, level{dn};
    std::set<std::string> seen{lower(dn)};
    while (!level.empty()) {
        std::vector<std::string> next;
        for (size_t at = 0; at < level.size(); at += together) {
            std::string filter = "(|";
            for (size_t i = at; i < std::min(at + together, level.size()); ++i) filter += "(member=" + ldap::escape_filter(level[i]) + ")";
            for (const ldap::Entry& g : c.search(base, filter + ")", {"cn"})) {
                if (!seen.insert(lower(g.dn)).second) continue;
                if (seen.size() > most) throw ldap::Error("more than 5000 groups");
                if (const std::string cn = first(g, "cn"); !cn.empty()) out.push_back(cn);
                next.push_back(g.dn);
            }
        }
        level = std::move(next);
    }
    return out;
}

// The names of the groups the entry is in. The filter's %(user)s is the entry's DN, or the name for posixGroup.
std::vector<std::string> groups_of(ldap::Connection& c, const Settings& s, const std::string& dn, const std::string& name) {
    if (s.ldap_group_search_base.empty()) return {};
    std::string filter = s.ldap_group_filter;
    if (filter.empty()) {
        if (s.ldap_group_type == "groupOfNames") filter = "(&(objectClass=groupOfNames)(member=%(user)s))";
        else if (s.ldap_group_type == "groupOfUniqueNames") filter = "(&(objectClass=groupOfUniqueNames)(uniqueMember=%(user)s))";
        else if (s.ldap_group_type == "posixGroup") filter = "(&(objectClass=posixGroup)(memberUid=%(user)s))";
        else return nested_groups(c, s.ldap_group_search_base, dn);
    }
    const std::string who = s.ldap_group_type == "posixGroup" ? ldap::escape_filter(name) : ldap::escape_filter(dn);
    std::vector<std::string> out;
    for (const ldap::Entry& g : c.search(s.ldap_group_search_base, ldap::substitute(filter, who), {"cn"}))
        if (const std::string cn = first(g, "cn"); !cn.empty()) out.push_back(cn);
    return out;
}
}  // namespace

std::optional<std::int64_t> ldap_sign_in(Db& db, const std::string& username, const std::string& password) {
    const Settings& s = settings();
    if (s.ldap_uri.empty()) return {};
    const std::string shown = printable(username);
    const auto refuse = [&](const std::string& why) {
        std::println(stderr, "LDAP sign-in for {} refused: {}", shown, why);
        return std::optional<std::int64_t>{};
    };
    // Nothing is sent for an empty password: a server answers success to an empty one.
    if (password.empty()) return refuse("empty password");
    if (username.empty() || username.size() > 150 || shown != username || username.front() == ' ' || username.back() == ' ')
        return refuse("name empty, too long, with control characters or a space at either end");

    try {
        ldap::Connection c(options());
        if (!s.ldap_bind_dn.empty() && !c.bind(s.ldap_bind_dn, s.ldap_bind_password)) {
            std::println(stderr, "LDAP configuration fault: the service account {} cannot bind; check ldap_bind_dn and ldap_bind_password", s.ldap_bind_dn);
            return {};  // the local password is still tried
        }
        const auto wanted = attribute_pairs(s.ldap_attributes);
        std::vector<std::string> attributes;
        for (const auto& [ours, theirs] : wanted) attributes.push_back(theirs);

        // A template without a service account: servers refuse searches before a bind, so the person binds first, as the DN the template makes.
        std::string template_dn;
        bool bound = false;
        if (!s.ldap_user_dn_template.empty()) template_dn = ldap::substitute(s.ldap_user_dn_template, ldap::escape_dn(username));
        if (!template_dn.empty() && s.ldap_bind_dn.empty()) {
            if (!c.bind(template_dn, password)) return refuse("wrong password or no such entry");
            bound = true;
        }

        std::vector<ldap::Entry> found;
        if (!template_dn.empty()) {
            found = c.search(template_dn, "(objectClass=*)", attributes, ldap::Scope::base);
        } else {
            if (s.ldap_user_search_base.empty()) {
                std::println(stderr, "LDAP configuration fault: ldap_user_search_base is not set");
                return {};
            }
            found = c.search(s.ldap_user_search_base, ldap::substitute(s.ldap_user_filter, ldap::escape_filter(username)), attributes);
        }
        if (found.size() != 1) return refuse(found.empty() ? "no entry has this name" : "more than one entry has this name");
        const ldap::Entry& e = found[0];

        const std::vector<std::string> groups = groups_of(c, s, e.dn, username);
        const auto member = [&](const std::string& g) { return std::ranges::find(groups, g) != groups.end(); };
        if (!s.ldap_require_group.empty() && !member(s.ldap_require_group)) return refuse("not in the required group");
        if (!bound && !c.bind(e.dn, password)) return refuse("wrong password");

        Outside who;
        who.source = "ldap";
        who.subject = e.dn;
        who.username = lower(username);
        for (const auto& [ours, theirs] : wanted) {
            if (ours == "first_name") who.first_name = first(e, theirs);
            else if (ours == "last_name") who.last_name = first(e, theirs);
            else if (ours == "email") who.email = first(e, theirs);
        }
        if (!s.ldap_active_group.empty()) who.active = member(s.ldap_active_group);
        if (!s.ldap_superuser_group.empty()) who.superuser = member(s.ldap_superuser_group);
        if (s.ldap_mirror_groups) who.groups = groups;
        who.by_name = true;
        who.create = s.ldap_create_users;
        who.make_groups = s.ldap_mirror_groups;
        const Admission a = admit(db, who);
        if (!a.refused.empty()) return refuse(a.refused);
        return a.user;
    } catch (const ldap::Error& why) {
        std::println(stderr, "LDAP sign-in for {} failed: {}", shown, why.what());
        return {};
    }
}

}  // namespace nbx
