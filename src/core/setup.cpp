#include "core/setup.hpp"

#include <filesystem>
#include <fstream>
#include <sstream>

#include "core/auth.hpp"
#include "extras/events.hpp"

namespace nbx {
namespace {

std::string read_file(const std::string& path) {
    std::ifstream in(path);
    if (!in) throw std::runtime_error("cannot read " + path);
    std::ostringstream out;
    out << in.rdbuf();
    return out.str();
}

}  // namespace

void create_database(const std::string& path, const std::string& root, const std::string& admin, const std::string& password) {
    if (std::filesystem::exists(path)) throw std::runtime_error(path + " already exists");
    const std::string schema = read_file(root + "/generated/schema.sql");
    const Json initial = Json::parse(read_file(root + "/spec/initial.json"));
    Db db(path, Db::Mode::ReadWrite);
    prepare_database(db);
    prepare_events(db);
    Transaction t(db);
    db.exec(schema);
    for (const Json& type : initial["types"]) {
        db.insert("django_content_type", {{"id", type["id"]}, {"app_label", type["app_label"]}, {"model", type["model"]}});
        if (!type["public"].is_null()) db.insert("core_objecttype", {{"contenttype_ptr_id", type["id"]}, {"public", type["public"]}, {"features", type["features"]}});
    }
    const std::string now = now_text();
    for (const Json& p : initial["module_type_profiles"])
        db.insert("dcim_moduletypeprofile", {{"created", now}, {"last_updated", now}, {"custom_field_data", "{}"}, {"description", ""}, {"comments", ""}, {"name", p["name"]}, {"schema", p["schema"].dump()}});
    const auto user = db.insert("users_user", {{"password", hash_password(password)}, {"is_superuser", 1}, {"username", admin}, {"first_name", ""}, {"last_name", ""},
                                               {"email", ""}, {"is_active", 1}, {"date_joined", now}});
    db.insert("users_userconfig", {{"user_id", user}, {"data", "{}"}});
    t.commit();
}

}  // namespace nbx
