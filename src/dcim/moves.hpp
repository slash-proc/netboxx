// Names that depend on where a module sits, and moving a module with everything in it to another bay.
#pragma once
#include "core/rules.hpp"

namespace nbx {

std::vector<std::string> raw_positions(Writer& w, Json bay);                     // of the bays around a bay and its own, outermost first
std::vector<std::string> resolve_positions(std::vector<std::string> raw);       // a position may refer to the one below it
inline std::vector<std::string> bay_positions(Writer& w, const Json& bay) { return resolve_positions(raw_positions(w, bay)); }
// Fills in {module} and {vc_position}; throws Rejected if it cannot.
std::string fill_in(std::string text, const std::vector<std::string>& positions, bool module, const Json& device);

void check_move(Writer& w, const Object& module);  // before saving a module with another bay or device
void carry_out_move(Writer& w, const Object& module);  // after saving it

}  // namespace nbx
