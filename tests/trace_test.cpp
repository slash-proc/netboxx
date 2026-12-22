// Re-trace every cable path NetBox computed for the demo data and compare. Needs reference/demo.sqlite.
#include <filesystem>
#include <print>

#include "dcim/trace.hpp"

using namespace nbx;

int main(int, char** argv) {
    const std::string root = argv[1], file = root + "/reference/demo.sqlite";
    if (!std::filesystem::exists(file)) {
        std::println("skipped: run tools/import_reference.py first");
        return 77;
    }
    Db db(file);
    const Catalog cat(root + "/spec/connections.json", db);
    Store store(cat, db);
    int checked = 0, wrong = 0;
    for (const Json& row : db.query("SELECT * FROM dcim_cablepath ORDER BY id")) {
        const Json want = Json::parse(row["path"].get<std::string>());
        std::vector<Node> origins;
        for (const Json& n : want[0]) {
            const std::string s = n;
            origins.push_back({cat.by_content_type(std::stoll(s)), std::stoll(s.substr(s.find(':') + 1))});
        }
        Json got = Json::array();
        const auto p = trace(store, origins);
        if (p)
            for (const auto& hop : p->hops) {
                Json h = Json::array();
                for (const Node& n : hop) h.push_back(std::to_string(n.entry->content_type) + ":" + std::to_string(n.id));
                got.push_back(h);
            }
        ++checked;
        if (!p || got != want || p->complete != (row["is_complete"] == 1) || p->active != (row["is_active"] == 1) || p->split != (row["is_split"] == 1)) {
            if (++wrong <= 5) std::println(stderr, "path {}:\n  want {}\n  got  {}", row["id"].dump(), want.dump(), got.dump());
        }
    }
    std::println("{} paths traced, {} differ", checked, wrong);
    return wrong != 0 || checked == 0;
}
