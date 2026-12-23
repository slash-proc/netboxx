// What NetBox's models check and do beyond their fields. Each part of the application adds its own.
#include "core/rules.hpp"

namespace nbx {

const Rules& rules_for(const std::string& key) {
    static const RuleMap all = [] {
        RuleMap m;
        circuit_rules(m);
        ip_rules(m);
        other_rules(m);
        device_rules(m);
        image_rules(m);
        cable_rules(m);
        // Changing these has effects we do not carry out.
        for (const char* k : {"core.datafile", "core.autosyncrecord", "core.job", "core.managedfile", "core.objectchange", "core.objecttype", "core.configrevision",
                              "extras.script", "extras.scriptmodule", "extras.cachedvalue", "extras.taggeditem", "dcim.cablepath", "dcim.cabletermination"})
            m[k].refusal = "This type of object cannot be changed here.";
        m["core.job"].delete_only = true;  // jobs can be deleted, as in the original
        return m;
    }();
    static const Rules none;
    const auto it = all.find(key);
    return it == all.end() ? none : it->second;
}

}  // namespace nbx
