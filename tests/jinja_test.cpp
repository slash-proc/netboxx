// Compares our templates with what the real Jinja2 made of the same (tools/make_jinja_cases.py).
#include <chrono>
#include <fstream>

#include "extras/jinja.hpp"
#include "check.hpp"

using namespace nbx;

static std::string run(const std::string& source, const jinja::Context& context = {}) {
    try { return jinja::render(source, context); } catch (const py::Error& e) { return e.type; }
}

int main(int, char** argv) {
    std::ifstream in(std::string(argv[1]) + "/tests/jinja_cases.json");
    const Json all = Json::parse(in);
    for (const Json& c : all["cases"]) {
        jinja::Context context;
        for (const auto& [k, v] : all["context"].items()) context.emplace_back(k, py::from_json(v));
        Json got;
        try {
            got = {{"want", jinja::render(c["source"], context, c.contains("options") ? jinja::options_from(c["options"]) : jinja::Options{})}};
        } catch (const py::Error& e) { got = {{"error", e.type}, {"message", e.what()}}; }
        Json want = c;
        want.erase("source"), want.erase("options");
        same(got, want, c["source"].get<std::string>() + (c.contains("options") ? "  " + c["options"].dump() : ""));
    }
    // Greedy templates end with an error, soon.
    for (const char* s : {"{% for i in range(99999) %}{% for j in range(99999) %}{% endfor %}{% endfor %}", "{{ 'a' * 9999999999 }}", "{% macro m() %}{{ m() }}{% endmacro %}{{ m() }}", "{{ 9 ** 9 ** 9 ** 9 }}", "{{ '%999999999d' % 1 }}",
                          "{% set ns = namespace(s='x') %}{% for i in range(99) %}{% set ns.s = ns.s ~ ns.s %}{% endfor %}", "{{ '{:999999999999}'.format(1) }}", "{{ 'a'.ljust(99999999999) }}"}) {
        const auto start = std::chrono::steady_clock::now();
        const std::string out = run(s);
        yes(std::chrono::steady_clock::now() - start < std::chrono::seconds(25), std::string("takes too long: ") + s);
        yes(out.ends_with("Error"), std::string("ends with an error: ") + s + " gave " + out.substr(0, 60));
    }
    return report();
}
