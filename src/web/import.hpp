// What the import takes for each type (spec/import.json), shared with the export.
#pragma once
#include <string>

#include "core/db.hpp"
#include "core/store.hpp"

namespace nbx {

// The columns of each model's bulk import form, read once from the spec folder of the given root.
const Json& import_spec(const std::string& root);

// Whether the import takes a column of this name for the type (the export writes only those).
bool takes_column(Store& s, const Entry& e, const std::string& name);

}  // namespace nbx
