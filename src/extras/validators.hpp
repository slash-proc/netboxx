// Custom validator classes in Python: "module.ClassName" in CUSTOM_VALIDATORS and PROTECTION_RULES, from <database>.validators/.
#pragma once
#include <string>

namespace nbx {

// Sets the Python validators of this server. Without this call such names are refused.
void use_python_validators(const std::string& root, const std::string& database);

}  // namespace nbx
