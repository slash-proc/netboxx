#include "core/catalog.hpp"

#include <fstream>
#include <stdexcept>

namespace nbx {

Catalog::Catalog(const std::string& path, Db& db) {
    std::ifstream in(path);
    if (!in) throw std::runtime_error("cannot read " + path);
    root_ = Json::parse(in);
    for (const App& app : apps())
        for (const Model& m : app.models) {
            static const Json empty = Json::object();
            Entry e{.model = &m, .spec = &empty, .key = std::string(m.key), .api_path = {}, .list_path = {}};
            if (auto it = root_["models"].find(e.key); it != root_["models"].end()) {
                e.spec = &*it;
                e.api_path = it->value("api_path", "");
                e.list_path = it->value("list_path", "");
                if (it->contains("serializer") && (*it)["serializer"].is_number()) e.serializer = (*it)["serializer"];
                if (it->contains("nested_serializer") && (*it)["nested_serializer"].is_number()) e.nested = (*it)["nested_serializer"];
            }
            for (const Field& f : m.fields) {
                if (f.has(PrimaryKey)) e.pk = &f;
                if (f.django_type == "LtreeField") e.tree_path = &f;
            }
            entries_.emplace(e.key, e);
        }
    for (const Json& row : db.query("SELECT id, app_label, model FROM django_content_type"))
        if (auto it = entries_.find(row["app_label"].get<std::string>() + "." + row["model"].get<std::string>()); it != entries_.end()) {
            it->second.content_type = row["id"];
            types_[it->second.content_type] = &it->second;
        }
    for (auto& [key, e] : entries_) {
        if (!e.list_path.empty()) list_[e.list_path] = &e;
        if (!e.api_path.empty()) api_[e.api_path] = &e;
    }
}

const Entry* Catalog::find(string_view key) const {
    const auto it = entries_.find(key);
    return it == entries_.end() ? nullptr : &it->second;
}
const Entry& Catalog::at(string_view key) const {
    if (const Entry* e = find(key)) return *e;
    throw std::runtime_error("unknown model " + std::string(key));
}
const Entry* Catalog::by_list_path(string_view path) const {
    const auto it = list_.find(path);
    return it == list_.end() ? nullptr : it->second;
}
const Entry* Catalog::by_api_path(string_view path) const {
    const auto it = api_.find(path);
    return it == api_.end() ? nullptr : it->second;
}
const Entry* Catalog::by_content_type(std::int64_t id) const {
    const auto it = types_.find(id);
    return it == types_.end() ? nullptr : it->second;
}

}  // namespace nbx
