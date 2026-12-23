// YAML as PyYAML reads and writes it. reference/bulk/yaml.json has its answers to many random documents.
#include <format>
#include <fstream>

#include "core/yaml.hpp"
#include "check.hpp"

using namespace nbx;

int main(int argc, char** argv) {
    const Json type = parse_yaml(R"(---
manufacturer: Cisco   # a comment
model: 'It''s "C9300"'
u_height: 1.0
is_full_depth: yes
part_number: "0123"
note: 010
comments: |
  # Heading

  text
folded: >-
  one
  two

  three
interfaces:
- name: eth0
  type: 1000base-t
- {name: eth1, type: other, tags: [a, "b c", ]}
empty:
base: &base {a: 1, b: 2}
more:
  <<: *base
  b: 3
end_of_life: 2030-01-31
)");
    same(type["manufacturer"], "Cisco", "plain");
    same(type["model"], "It's \"C9300\"", "single quotes");
    same(type["is_full_depth"], true, "yes is true");
    same(type["part_number"], "0123", "quoted number");
    same(type["note"], 8, "octal");
    same(type["comments"], "# Heading\n\ntext\n", "kept lines");
    same(type["folded"], "one two\nthree", "folded lines");
    same(type["interfaces"], Json::parse(R"([{"name":"eth0","type":"1000base-t"},{"name":"eth1","type":"other","tags":["a","b c"]}])"), "lists");
    same(type["empty"], nullptr, "nothing");
    same(type["more"], Json::parse(R"({"a":1,"b":3})"), "merged");
    same(type["end_of_life"], "2030-01-31", "dates stay text");
    same(parse_yaml_all("a: 1\n---\nb: 2\n...\n"), Json::parse(R"([{"a":1},{"b":2}])"), "documents");
    same(parse_yaml_all("# nothing\n"), Json::array(), "no documents");

    const auto why = [](const std::string& text) { try { parse_yaml(text); } catch (const YamlError& e) { return std::string(e.what()); } return std::string(); };
    same(why("a: 1\n\tb: 2\n"), "line 2, column 2: tabs cannot be used to indent", "tabs");
    same(why("a: b: c\n"), "line 1, column 5: a key is not allowed here", "two keys");
    yes(why("a: [1, 2\n").contains("never closed"), "open list");
    yes(why("a: !!python/object:os.system x\n").contains("not supported"), "foreign tags");
    yes(why(std::string(5000, '[')).contains("too deeply"), "depth");
    yes(why("a: \"\xff\"\n").contains("UTF-8"), "encoding");
    std::string bomb = "a0: &a0 [x, x, x, x, x, x, x, x, x, x]\n";
    for (int i = 1; i < 10; ++i) {
        bomb += std::format("a{0}: &a{0} [", i);
        for (int n = 0; n < 10; ++n) bomb += std::format("{}*a{}", n ? ", " : "", i - 1);
        bomb += "]\n";
    }
    yes(why(bomb).contains("too much"), "aliases that multiply");
    same(to_yaml(Json::parse(R"({"b":"yes","a":[1.0,null,{"x":""}],"c":[],"d":"two\nlines"})")), "b: 'yes'\na:\n- 1.0\n- null\n- x: ''\nc: []\nd: 'two\n\n  lines'\n", "written");
    same(to_yaml(Json::parse(R"({"b":1,"a":2})"), true), "a: 2\nb: 1\n", "sorted");

    std::ifstream in((argc > 1 ? std::string(argv[1]) : ".") + "/reference/bulk/yaml.json");
    if (in) {
        const Json all = Json::parse(in);
        for (const Json& c : all["dump"]) same(to_yaml(c[0], c[1].get<bool>()), c[2].get<std::string>(), "written like PyYAML");
        for (const Json& c : all["load"]) {
            Json got;
            try { got = parse_yaml_all(c[0]); } catch (const YamlError& e) { got = e.what(); }
            same(got, c[1], "read like PyYAML: " + c[0].dump());
        }
        int stricter = 0, looser = 0;  // broken documents: never a different meaning, and rarely a different verdict
        for (const Json& c : all["broken"]) {
            Json got;
            try { got = parse_yaml_all(c[0]); } catch (const YamlError&) { stricter += !c[1].is_null(); continue; }
            if (c[1].is_null()) ++looser;
            else same(got, c[1], "damaged, but read alike: " + c[0].dump());
        }
        std::println("damaged documents: {} of {} only we refuse, {} only we accept", stricter, all["broken"].size(), looser);
    }
    return report();
}
