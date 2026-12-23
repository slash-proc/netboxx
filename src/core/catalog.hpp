// Joins the compiled model metadata with spec/connections.json: relations, filters, API shapes and page layouts.
#pragma once
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/db.hpp"
#include "core/meta.hpp"

namespace nbx {

struct Entry {
    const Model* model;
    const Json* spec;
    std::string key, api_path, list_path;
    int serializer = -1, nested = -1;
    std::int64_t content_type = 0;
    const Field* pk = nullptr;
    const Field* tree_path = nullptr;  // set for hierarchical models
};

bool has_feature(const Entry& e, const char* name);  // "journaling", "bookmarks", "notifications", "tags", ...

class Catalog {
public:
    Catalog(const std::string& connections_json, Db& db);
    const Entry& at(string_view key) const;
    const Entry* find(string_view key) const;
    const Entry* by_list_path(string_view path) const;
    const Entry* by_api_path(string_view path) const;
    const Entry* by_content_type(std::int64_t id) const;
    const Json& serializer(int id) const { return root_["serializers"][size_t(id)]["fields"]; }
    const Json& root() const { return root_; }
    // spec/quick_add.json: form type -> field -> type it picks, where the original offers quick add (see tools/quick_add_spec.py).
    const Json& quick_add() const { return quick_add_; }
    const std::map<std::string, Entry, std::less<>>& entries() const { return entries_; }

    // A built-in choice list (IATA, ISO_3166, UN_LOCODE) as NetBox has it; read from spec/choices on first use.
    struct Choice { Json value; std::string label; };
    struct Builtin { std::vector<Choice> choices; std::unordered_map<std::string, std::size_t> at; };  // at: position by value
    const Builtin& builtin(std::string_view name) const;
    // The label of a value in a choice set (its built-in list, then its own), or nullopt when it is not one of them.
    std::optional<std::string> choice_label(const Json& set, const Json& value) const;
    // All choices of a set in the order it shows them.
    std::vector<Choice> choices(const Json& set) const;
    std::size_t choice_count(const Json& set) const;

private:
    Json root_, quick_add_ = Json::object();
    std::string choices_dir_;
    mutable std::mutex builtin_lock_;
    mutable std::map<std::string, Builtin, std::less<>> builtins_;
    std::map<std::string, Entry, std::less<>> entries_;
    std::map<std::string, const Entry*, std::less<>> list_, api_;
    std::map<std::int64_t, const Entry*> types_;
};

}  // namespace nbx
