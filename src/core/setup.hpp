// Makes a new, empty installation: NetBox's tables, its built-in object types and one administrator.
#pragma once
#include <string>

namespace nbx {
void create_database(const std::string& path, const std::string& root, const std::string& admin, const std::string& password);  // throws if the file exists
}
