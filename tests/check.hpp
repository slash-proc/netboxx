// The least a test needs.
#pragma once
#include <print>
#include <string>

inline int failures = 0, checks = 0;

template <class A, class B>
void same(const A& got, const B& want, const std::string& what) {
    ++checks;
    if (got == want) return;
    ++failures;
    std::println(stderr, "FAILED {}\n  got  {}\n  want {}", what, nlohmann::ordered_json(got).dump(), nlohmann::ordered_json(want).dump());
}
inline void yes(bool ok, const std::string& what) { same(ok, true, what); }
template <class E, class F>
void throws(F&& f, const std::string& what) {
    ++checks;
    try { f(); } catch (const E&) { return; } catch (const std::exception& e) { std::println(stderr, "FAILED {}: {}", what, e.what()); ++failures; return; }
    ++failures;
    std::println(stderr, "FAILED {}: nothing was thrown", what);
}
inline int report() {
    std::println("{} checks, {} failed", checks, failures);
    return failures != 0;
}
