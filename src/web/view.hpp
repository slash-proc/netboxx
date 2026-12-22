// Builds the data each page template needs. Layouts and columns come from the catalog.
#pragma once
#include "core/store.hpp"

namespace nbx {

class View {
public:
    explicit View(Store& store) : s_(store) {}

    Json navigation(string_view path) const;
    Json table(const Entry& e, const Query::Args& args, bool embedded);  // throws BadRequest
    Json filters(const Entry& e, const Query::Args& args);
    Json detail(const Entry& e, const Json& row);
    Json home();
    Json search(const std::string& text);

private:
    Json cell(const Entry& e, const Json& row, const std::string& path, int depth = 0);  // null = cannot resolve
    Json link(const Entry& e, const Json& row);
    Json panel(const Entry& e, const Json& row, const Json& def);
    Json attribute(const Entry& e, const Json& row, const Json& def);
    Json connection(const Entry& e, const Json& row);
    Json neighbours(const Entry& e, const Json& row);
    Json related_counts(const Entry& e, const Json& row);

    Store& s_;
};

std::string url_encode(const std::string& s);
std::string href(const Entry& e, const Json& id);

}  // namespace nbx
