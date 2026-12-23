// Pictures of device types and those attached to objects: names, files and what they may be attached to.
#include <algorithm>

#include "core/rules.hpp"

namespace nbx {
namespace {

// Files are named after the object they are attached to, or as they were sent for device types.
std::string wanted_name(const Object& o, const std::string& type, const std::string& file) {
    if (o.e->key == "dcim.devicetype") return "devicetype-images/" + valid_file_name(file);
    static const std::vector<std::string> known{"avif", "bmp", "gif", "jpeg", "jpg", "png", "webp"};
    const auto dot = file.rfind('.');
    std::string ending = dot == std::string::npos || dot == 0 ? "" : file.substr(dot + 1);
    std::ranges::transform(ending, ending.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    std::string stem = valid_file_name(o.truthy("name") ? o["name"].get<std::string>() : ending.empty() ? file : file.substr(0, dot));
    if (stem.empty()) stem = "unnamed";
    return "image-attachments/" + type + "_" + o["object_id"].dump() + "_" + stem + (std::ranges::contains(known, ending) ? "." + ending : "");
}

void keep_uploads(Writer& w, Object& o) {
    for (const char* column : {"image", "front_image", "rear_image"}) {
        if (!o.has(column)) continue;
        const auto sent = o.special.find("upload_" + std::string(column));
        if (sent != o.special.end() && is_upload(*sent)) {
            const std::string type = o.has("object_type_id") ? std::string(w.s.cat.by_content_type(o["object_type_id"])->model->name) : "";
            const std::string name = free_media_name(w.db, wanted_name(o, type, (*sent)["name"]));
            if (name.empty()) invalid(column, "This file name cannot be used.");
            const auto& content = (*sent)["content"].get_binary();
            w.files.write(w.db, name, {content.begin(), content.end()});
            o[column] = name;
            o.special.erase(sent);
        }
        if (o.changed(column) && o.old(column).is_string()) w.files.drop(o.old(column));
    }
}
void drop_files(Writer& w, Object& o) {
    for (const char* column : {"image", "front_image", "rear_image"})
        if (o.has(column) && o[column].is_string()) w.files.drop(o[column]);
}

}  // namespace

void image_rules(RuleMap& m) {
    for (const char* key : {"dcim.devicetype", "extras.imageattachment"}) m[key].before_save = keep_uploads, m[key].after_delete = drop_files;
    Rules& picture = m["extras.imageattachment"];
    picture.validate = [](Writer& w, Object& o) {
        const Entry* e = w.s.cat.by_content_type(o["object_type_id"]);
        if (e && w.s.get(*e, o["object_id"]).is_null()) invalid(all_fields, "Invalid parent object: " + type_label(w, o["object_type_id"]) + " ID " + o["object_id"].dump());
    };
    picture.clean = [](Writer& w, Object& o) {
        const Entry* e = w.s.cat.by_content_type(o["object_type_id"]);
        const Json features = e ? e->spec->value("features", Json::array()) : Json::array();
        if (std::ranges::find(features, Json("image_attachments")) == features.end()) invalid(all_fields, "Image attachments cannot be assigned to this object type (" + type_label(w, o["object_type_id"]) + ").");
    };
}

}  // namespace nbx
