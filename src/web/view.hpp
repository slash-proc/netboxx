// Builds the data each page template needs. Layouts and columns come from the catalog.
#pragma once
#include <array>
#include <functional>

#include "core/store.hpp"

namespace nbx {

// Where the paginator shows and whether rows are striped, by the person's preferences; added to each table.
Json table_look(Store& s);

// A list of some of a type's rows, such as the connections: its own address, a condition and its columns {label, name, path}.
struct Shape {
    std::string list_path, where;
    std::vector<std::array<std::string, 3>> columns;
    bool all = false;                          // every row on one page
    std::function<void(Query&)> narrow{};      // more conditions, with bound parameters
};

class View {
public:
    explicit View(Store& store) : s_(store) {}

    Json navigation(string_view path) const;
    Json table(const Entry& e, const Query::Args& args, bool embedded, const Shape* shape = nullptr);  // throws BadRequest
    Json filters(const Entry& e, const Query::Args& args);
    Json filter_panel(const Entry& e, const Query::Args& args, const std::string& root);  // spec/filter_forms.json
    Json columns(const Entry& e);  // {"name", "label", "on"}: those shown first, in their order
    Json detail(const Entry& e, const Json& row);
    // For the first page
    Json numbers(const std::vector<std::string>& models);  // how many of each the viewer sees
    Json racks();     // every rack as a small elevation, by site
    Json networks();  // the fullest prefixes
    Json cabling();   // cables by type
    Json search(const Query::Args& args);      // the page: NetBox's parameters q, obj_types and lookup, and "group"
    Json search_brief(const std::string& text);  // the list under the search box
    Json connection(const Entry& e, const Json& row);  // the cable path from an endpoint; null if none

private:
    Json cell(const Entry& e, const Json& row, const std::string& path, int depth = 0);  // null = cannot resolve
    struct Col { std::string name, path, label{}; };  // label: when the list gives its own
    std::vector<Col> chosen_columns(const Entry& e, const std::vector<std::string>& names);
    std::vector<std::string> column_names(const Entry& e, const Query::Args& args, bool embedded);
    Json custom_value(const Json& field, const Json& row);
    const std::vector<Json>& custom_fields(const Entry& e);
    std::string column_label(const Entry& e, const std::string& name);
    Json link(const Entry& e, const Json& row);
    Json panel(const Entry& e, const Json& row, const Json& def);
    Json attribute(const Entry& e, const Json& row, const Json& def);
    Json neighbours(const Entry& e, const Json& row);
    Json related_counts(const Entry& e, const Json& row);

    Store& s_;
    std::map<std::string, std::vector<Json>> custom_fields_;
};

std::string url_encode(const std::string& s);
// The address of a list with the parameters of args, without drop, and with add.
std::string query_string(const Query::Args& args, const std::vector<std::string>& drop = {}, const Query::Args& add = {});
std::string table_name(const Entry& e);  // as in preferences: "SiteTable"
std::string href(const Entry& e, const Json& id);
std::string heading(const Entry& e);  // "IP Addresses"

}  // namespace nbx
