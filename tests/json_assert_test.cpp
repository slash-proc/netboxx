// A missing key of a const JSON object is an exception (JSON_ASSERT), not an abort, in every build type.
#include <nlohmann/json.hpp>

#include <stdexcept>
#include <string>

#include "check.hpp"

int main() {
    const nlohmann::ordered_json row = {{"id", 1}};
    throws<std::logic_error>([&] { (void)row["missing"]; }, "a missing key of a const object throws");
    std::string text;
    try { (void)row["missing"]; } catch (const std::logic_error& why) { text = why.what(); }
    yes(text.starts_with("JSON_ASSERT failed: "), "the message names the failed check: " + text);
    same(row["id"].get<int>(), 1, "a present key still reads");
    return report();
}
