#include "core/catalog.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <stdexcept>

#include "plugins/describe.hpp"

namespace nbx {

Catalog::Catalog(const std::string& path, Db& db) : choices_dir_((std::filesystem::path(path).parent_path() / "choices").string()) {
    std::ifstream in(path);
    if (!in) throw std::runtime_error("cannot read " + path);
    root_ = Json::parse(in);
    if (std::ifstream quick((std::filesystem::path(path).parent_path() / "quick_add.json").string()); quick) quick_add_ = Json::parse(quick);
    add_plugin_types(root_);  // before anything points into it
    std::vector<const Model*> all;
    for (const App& app : apps())
        for (const Model& m : app.models) all.push_back(&m);
    for (const Model& m : plugin_models()) all.push_back(&m);
    for (const Model* each : all) {
        const Model& m = *each;
        static const Json empty = Json::object();
        Entry e{.model = &m, .spec = &empty, .key = std::string(m.key), .api_path = {}, .list_path = {}};
        if (auto it = root_["models"].find(e.key); it != root_["models"].end()) {
            e.spec = &*it;
            e.api_path = it->value("api_path", "");
            e.list_path = it->value("list_path", "");
            // Parts of device and module types have forms in NetBox but no list. They get one, so all pages work for them as well.
            if (e.list_path.empty() && it->contains("form") && (*it)["form"].is_object() && e.api_path.starts_with("/api/") && (e.key.ends_with("template") || e.key == "ipam.fhrpgroupassignment")) {
                e.list_path = e.api_path.substr(4);
                Json columns = Json::array(), usual = Json::array();
                for (const char* name : {"name", "label", "group", "interface", "priority", "type", "mgmt_only", "enabled", "positions", "position", "power_port", "feed_leg", "device_type", "module_type", "description"})
                    for (const Field& f : m.fields)
                        if (f.name == name) {
                            columns.push_back({{"name", name}, {"accessor", nullptr}, {"label", name == std::string("mgmt_only") ? Json("Management only") : Json()}, {"class", "Column"}});
                            if (f.name != "device_type" && f.name != "module_type" && f.name != "description") usual.push_back(name);
                        }
                (*it)["table"] = {{"columns", columns}, {"default", usual}};
            }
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

bool has_feature(const Entry& e, const char* name) {
    const auto f = e.spec->find("features");
    return f != e.spec->end() && f->is_array() && std::ranges::find(*f, Json(name)) != f->end();
}

}  // namespace nbx

namespace nbx {

const Catalog::Builtin& Catalog::builtin(std::string_view name) const {
    static const Builtin none;
    static const std::map<std::string, std::string, std::less<>> files{{"IATA", "IATA.tsv"}, {"ISO_3166", "ISO_3166.tsv"}, {"UN_LOCODE", "UN_LOCODE.tsv"}};
    const auto file = files.find(name);
    if (file == files.end()) return none;
    std::lock_guard lock(builtin_lock_);
    if (const auto done = builtins_.find(name); done != builtins_.end()) return done->second;
    const std::string path = choices_dir_ + "/" + file->second;
    std::ifstream in(path);
    if (!in) throw std::runtime_error("cannot read " + path);
    Builtin& list = builtins_[std::string(name)];  // map nodes do not move, so the reference stays valid
    for (std::string line; std::getline(in, line);) {
        const auto tab = line.find('\t');
        if (tab == std::string::npos) continue;
        list.at[line.substr(0, tab)] = list.choices.size();
        list.choices.push_back({line.substr(0, tab), line.substr(tab + 1)});
    }
    return list;
}

namespace {
std::string label_text(const Json& label) { return label.is_string() ? label.get<std::string>() : label.dump(); }
}  // namespace

std::optional<std::string> Catalog::choice_label(const Json& set, const Json& value) const {
    if (!set.is_object()) return {};
    if (set.value("base_choices", Json()).is_string() && value.is_string()) {
        const Builtin& list = builtin(set.value("base_choices", Json()).get<std::string>());
        if (const auto at = list.at.find(value.get<std::string>()); at != list.at.end()) return list.choices[at->second].label;
    }
    if (set.value("extra_choices", Json()).is_string())
        for (const Json& c : Json::parse(set.value("extra_choices", Json()).get<std::string>()))
            if (c[0] == value) return label_text(c[1]);
    return {};
}

std::size_t Catalog::choice_count(const Json& set) const {
    const Json base = set.value("base_choices", Json()), extra = set.value("extra_choices", Json());
    return (base.is_string() ? builtin(base.get<std::string>()).choices.size() : 0) + (extra.is_string() ? Json::parse(extra.get<std::string>()).size() : 0);
}

std::vector<Catalog::Choice> Catalog::choices(const Json& set) const {
    std::vector<Choice> out;
    if (!set.is_object()) return out;
    if (set.value("base_choices", Json()).is_string()) {
        const Builtin& list = builtin(set.value("base_choices", Json()).get<std::string>());
        out.insert(out.end(), list.choices.begin(), list.choices.end());
    }
    if (set.value("extra_choices", Json()).is_string())
        for (const Json& c : Json::parse(set.value("extra_choices", Json()).get<std::string>())) out.push_back({c[0], label_text(c[1])});
    if (set.value("order_alphabetically", 0) == 1)
        std::ranges::stable_sort(out, {}, [](const Choice& c) { return c.value.dump(); });
    return out;
}

}  // namespace nbx
