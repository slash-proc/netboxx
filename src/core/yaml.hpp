// Reading and writing YAML the way NetBox does (PyYAML: YAML 1.1, so "yes" is true and "010" is 8).
// Dates stay text. Keys become text. Sizes and depth are limited, and aliases cannot blow up a document.
#pragma once
#include <stdexcept>
#include <string>

#include "core/db.hpp"

namespace nbx {

struct YamlError : std::runtime_error { using std::runtime_error::runtime_error; };  // says where: "line 3, column 5: ..."

Json parse_yaml(const std::string& text);            // one document; null when there is nothing in it
Json parse_yaml_all(const std::string& text);        // a list of the documents in it
std::string to_yaml(const Json& value, bool sorted = false);  // the text yaml.dump() makes; sorted: by key, its default

std::string python_float(double v);  // repr(): 1.0, 0.5, 1e+16

}  // namespace nbx
