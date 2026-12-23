// Custom script modules: one Python file each, kept in <database>.scripts/. The runner describes a file before anyone runs it.
#pragma once
#include <string>
#include <vector>

#include "core/db.hpp"

namespace nbx {

bool valid_module_file(const std::string& file);                       // "new_branch.py": letters, digits, _ and - before .py; no paths
std::string module_folder(const std::string& database);                 // the database path + ".scripts"
std::vector<std::string> module_files(const std::string& database);     // valid file names, sorted
// Stores the file when its content loads as a script. Returns "" when stored, else the reason. Without replace a name in use is refused; with it the file's content is replaced, and a refused content leaves the old one.
std::string store_module(const std::string& root, const std::string& python, const std::string& database, const std::string& file, const std::string& content, bool replace);
bool remove_module(const std::string& database, const std::string& file);
// The classes of the file as the runner describes them: {"classes": [...], "error": ""}; a file that does not load has its error.
Json describe_module(const std::string& root, const std::string& python, const std::string& database, const std::string& file);

}  // namespace nbx
