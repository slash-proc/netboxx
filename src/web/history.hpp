// Pages about changes: the change log, settings and their revisions, and the signed-in user's own account.
#pragma once
#include "core/store.hpp"

namespace nbx {

// Data for changes.html. of/id: only the changes to one object, else all the viewer may see. Paged and filtered by args.
Json change_list(Store& store, const Query::Args& args, const Entry* of = nullptr, const Json& id = nullptr);
Json change_page(Store& store, std::int64_t id);  // for change.html; null when missing or not visible

bool may_configure(const User& u, const Catalog& cat);
Json revision_list(Store& store);                      // for revisions.html
Json revision_page(Store& store, std::int64_t id);     // for revision.html: its settings, and what switching to it would change; null when missing
// For settings.html: every setting, from posted if given, else from the active revision. errors: from config_errors().
Json settings_page(Store& store, const Query::Args* posted, const Json& errors);
Json settings_input(const Query::Args& posted, Json& errors);  // the data of a new revision: only what differs from the defaults

Json profile_page(Store& store, const Query::Args& posted, const Json& errors, const std::string& notice);  // for profile.html
Json change_password(Store& store, const Query::Args& posted);  // errors {field: message}, or null when done; caller owns the transaction

}  // namespace nbx
