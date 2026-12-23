// Every filter that the original offers, with each lookup NetBox accepts after it, must be understood: none may answer
// "not supported yet". Then the network lookups that permission constraints use, on real rows.
#include "bench.hpp"

// The lookups after a field name, as NetBox's filtersets take them; "n" and "n..." negate.
const std::vector<std::string> lookups{"", "exact", "iexact", "n", "contains", "icontains", "ic", "nic", "startswith", "istartswith", "isw", "nisw", "endswith", "iendswith",
                                       "iew", "niew", "ie", "nie", "empty", "isnull", "in", "nin", "lt", "lte", "gt", "gte", "regex", "iregex", "net_contains",
                                       "net_contains_or_equals", "net_contained", "net_contained_or_equal", "net_host", "net_host_contained", "net_in", "net_mask_length",
                                       "net_mask_length__gte", "net_mask_length__lte", "family", "range_contains"};

int main(int, char** argv) {
    try {
        Bench b(argv[1]);
        size_t tried = 0;
        std::set<std::string> gaps;
        for (const auto& [key, e] : b.cat_->entries()) {
            if (!e.spec->contains("filters")) continue;
            for (const Json& f : (*e.spec)["filters"]) {
                const std::string name = f[0];
                for (const std::string& lookup : lookups) {
                    const std::string full = lookup.empty() ? name : name + "__" + lookup;
                    ++tried;
                    try {
                        Query q(*b.cat_, e);
                        q.filter({{full, "1"}});
                    } catch (const BadRequest& why) {
                        if (std::string(why.what()).contains("not supported yet")) gaps.insert(key + " " + full + ": " + why.what());
                    } catch (const std::exception&) {
                        // the value is wrong for this filter; that is a different matter
                    }
                }
            }
        }
        for (const auto& gap : gaps) std::println(stderr, "NOT SUPPORTED {}", gap);
        yes(tried > 1000, "the sweep covers every filter: " + std::to_string(tried));
        same(gaps.size(), size_t(0), "filters not supported");

        // Permission constraints with network lookups, against rows
        b.add("ipam.ipaddress", {{"address", "10.0.0.1/24"}});
        b.add("ipam.ipaddress", {{"address", "10.0.1.1/24"}});
        b.add("ipam.ipaddress", {{"address", "192.0.2.1/24"}});
        b.add("ipam.prefix", {{"prefix", "10.0.0.0/16"}});
        b.add("ipam.prefix", {{"prefix", "10.0.0.0/24"}});
        const auto matches = [&](const char* key, const char* lookup, const char* value) {
            const Entry& e = b.cat_->at(key);
            Query q(*b.cat_, e);
            q.where(q.match({{std::string(lookup), value}}, 0));
            return q.count(*b.db_);
        };
        same(matches("ipam.ipaddress", "address__net_host", "10.0.0.1"), 1, "the host of an address");
        same(matches("ipam.ipaddress", "address__net_host_contained", "10.0.0.0/16"), 2, "hosts within a network, mask ignored");
        same(matches("ipam.ipaddress", "address__net_contained", "10.0.0.0/8"), 2, "addresses inside a larger network");
        same(matches("ipam.ipaddress", "address__net_contained_or_equal", "10.0.0.0/24"), 1, "addresses inside a network or equal to it");
        same(matches("ipam.prefix", "prefix__net_contains", "10.0.0.1"), 2, "prefixes that contain an address");
        same(matches("ipam.prefix", "prefix__net_contains", "10.0.0.0/24"), 1, "prefixes that contain a network, strictly");
        same(matches("ipam.prefix", "prefix__net_contains_or_equals", "10.0.0.0/24"), 2, "or equal to it");
    } catch (const std::exception& e) {
        std::println(stderr, "STOPPED: {}", e.what());
        ++failures;
    }
    return report();
}
