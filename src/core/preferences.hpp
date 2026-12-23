// What a person prefers, kept in users_userconfig under dotted names as NetBox does: "pagination.per_page", "tables.SiteTable.columns".
#pragma once
#include "core/store.hpp"

namespace nbx {

Json preferences(Store& s);                                         // everything the viewer has set
Json preference(Store& s, std::string_view name, Json otherwise = nullptr);  // theirs, else DEFAULT_USER_PREFERENCES, else otherwise
Json lookup(const Json& data, std::string_view name);               // null when missing
// value null removes it. False when a name on the way already holds a plain value, or the name holds others. The caller owns the transaction.
bool set_preference(Store& s, std::string_view name, const Json& value);
// Rows per page: per_page from the request (1 to 1000), else the person's choice, else otherwise, else PAGINATE_COUNT.
int page_size(Store& s, const Query::Args& args, int otherwise = 0);

}  // namespace nbx
