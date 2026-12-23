// NetBox's objects as templates see them: device.site.name, device.interfaces.filter(enabled=True), dcim.Device.objects.all().
// Everything is looked up when a template asks for it, and nothing can be changed. As in NetBox a template sees all objects, whoever
// renders it; only passwords, keys and the like stay hidden.
#pragma once
#include "core/serialize.hpp"
#include "extras/jinja.hpp"

namespace nbx {

struct World {  // what one rendering looks at; must outlive its values
    explicit World(Store& s) : s(s), out(s, "") {}
    Store& s;
    Serializer out;
};

py::Value object_value(World& w, const Entry& e, const Json& row);   // None for a null row
py::Value rows_value(World& w, const Entry& e, std::vector<Json> rows);  // these, as a queryset
void add_models(World& w, jinja::Context& context);                  // "dcim", "ipam" ... with their models

// Renders a config or export template with its own settings and, when it comes from a data source, the files next to it.
// Throws py::Error; error_of() words it as NetBox does.
std::string render_template(World& w, const Entry& e, const Json& tpl, jinja::Context context);
std::string error_of(const py::Error& why, const Json& tpl);
std::string environment_problem(const Json& params);                 // what is wrong with "environment_params", or ""

Json config_template_of(Store& s, const Entry& e, const Json& row);  // of a device or virtual machine: its own, its role's or its platform's
Json config_context_of(World& w, const Entry& e, const Json& row);

}  // namespace nbx
