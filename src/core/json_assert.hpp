// Force-included in every target (CMakeLists.txt, -include) before nlohmann/json.hpp, so a failed check
// throws std::logic_error in debug and release alike, instead of abort() (assert) or undefined behaviour (NDEBUG).
#pragma once
#include <stdexcept>
#include <string>

[[noreturn]] inline void json_assert_failed(const char* condition) {
    throw std::logic_error(std::string("JSON_ASSERT failed: ") + condition);
}
#define JSON_ASSERT(x) (static_cast<bool>(x) ? static_cast<void>(0) : json_assert_failed(#x))
