// Joins the compiled model metadata with spec/connections.json: relations, filters, API shapes and page layouts.
#pragma once
#include <map>
#include <string>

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
    const std::map<std::string, Entry, std::less<>>& entries() const { return entries_; }

private:
    Json root_;
    std::map<std::string, Entry, std::less<>> entries_;
    std::map<std::string, const Entry*, std::less<>> list_, api_;
    std::map<std::int64_t, const Entry*> types_;
};

}  // namespace nbx
