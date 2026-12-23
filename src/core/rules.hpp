// What the parts of the application share with each other.
#pragma once
#include "core/write.hpp"

namespace nbx {
struct Node;
using RuleMap = std::map<std::string, Rules>;
void circuit_rules(RuleMap& m);
void ip_rules(RuleMap& m);
void other_rules(RuleMap& m);   // users, extras, tenancy, VPN
void device_rules(RuleMap& m);  // sites, racks, devices and their parts, virtual machines
void image_rules(RuleMap& m);   // after device_rules
void cable_rules(RuleMap& m);   // after circuit_rules

std::string type_label(Writer& w, const Json& type);  // "DCIM | site", as Django names a content type
std::string schema_error(const Json& schema, const Json& value);
std::string schema_problem(const Json& schema);  // what is wrong with the schema itself, or ""
void check_scope(Writer& w, Object& o);
void cache_scope(Writer& w, Object& o, const char* type, const char* id);
void follow_channels(Writer& w, Object& o);              // after an interface was saved: keeps channels and the parent's cable in step
void retrace_channels(Writer& w, const Json& parent);
inline void cache_scope(Writer& w, Object& o) { cache_scope(w, o, "scope_type_id", "scope_id"); }
bool wireless(const Json& interface_type);
bool virtual_interface(const Json& interface_type);
bool connectable(const Json& interface_type);
void rebuild_paths(Writer& w, const std::vector<Node>& touched);
}  // namespace nbx
