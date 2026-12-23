// Uploaded pictures: who may see them, how forms and REST requests send them, and the pages that show them.
#include "web/media.hpp"

#include <algorithm>
#include <format>

#include "web/parts.hpp"

namespace nbx {
namespace {

bool pictured(const Entry& e) { return std::ranges::contains(e.spec->value("features", Json::array()), Json("image_attachments")); }

std::string size_text(const Json& bytes) {
    if (!bytes.is_number()) return "";
    const double n = bytes.get<double>();
    return n < 1000 ? std::format("{} B", int(n)) : n < 1e6 ? std::format("{:.0f} kB", n / 1000) : std::format("{:.1f} MB", n / 1e6);
}

Query pictures_of(Visit& v, const Entry& e, const Json& id) {
    const Entry& pictures = v.store.cat.at("extras.imageattachment");
    Query q = v.store.visible(pictures);
    q.where(std::format("o.object_type_id = {} AND o.object_id = {}", e.content_type, q.param(id)));
    q.order("name");
    return q;
}

Json picture_cards(Visit& v, const std::vector<Json>& rows, const std::string& back) {
    const Entry& pictures = v.store.cat.at("extras.imageattachment");
    Json out = Json::array();
    for (const Json& r : rows) {
        const Json id = Store::id(pictures, r);
        const auto may = [&](const char* action, const std::string& page) {
            return v.store.viewer.can(action, pictures) && !v.store.allowed(pictures, id, action).is_null() ? href(pictures, id) + page + "?return_url=" + url_encode(back) : "";
        };
        out.push_back({{"src", "/media/" + r["image"].get<std::string>()}, {"name", v.store.display(pictures, r)}, {"description", r["description"]}, {"href", href(pictures, id)},
                       {"note", std::format("{} × {}", r["image_width"].dump(), r["image_height"].dump()) + (r["image_size"].is_null() ? "" : " · " + size_text(r["image_size"]))},
                       {"edit", may("change", "edit/")}, {"delete", may("delete", "delete/")}});
    }
    return out;
}

bool pictures_page(Visit& v) {
    const std::string end = "image-attachments/";
    if (!v.req.path.ends_with("/" + end) || v.posted) return false;
    const auto [list, id] = split_id(v.req.path.substr(0, v.req.path.size() - end.size()));
    const Entry* e = v.store.cat.by_list_path(list);
    if (!e || !all_digits(id) || !pictured(*e)) return false;
    const Json row = v.store.allowed(*e, std::stoll(id));
    if (row.is_null()) return v.not_found(), true;
    const Entry& pictures = v.store.cat.at("extras.imageattachment");
    if (!v.store.viewer.can("view", pictures)) return v.not_allowed(), true;
    object_header(v, *e, row, v.req.path);
    v.data["pictures"] = picture_cards(v, pictures_of(v, *e, row["id"]).rows(v.store.db), v.req.path);
    v.data["add"] = v.store.viewer.can("add", pictures) ? std::format("{}add/?object_type={}&object_id={}&return_url={}", pictures.list_path, e->key, id, url_encode(v.req.path)) : "";
    v.show(200, "pictures.html", v.store.display(*e, row));
    return true;
}

// Device types keep their front and rear pictures on the record itself.
Json type_pictures(const Json& row, const std::string& here) {
    Json out = Json::array();
    for (const auto& [column, label] : {std::pair{"front_image", "Front"}, std::pair{"rear_image", "Rear"}})
        if (row[column].is_string() && !row[column].get<std::string>().empty())
            out.push_back({{"src", "/media/" + row[column].get<std::string>()}, {"name", label}, {"description", ""}, {"href", here}, {"note", ""}, {"edit", ""}, {"delete", ""}});
    return out;
}

void on_object(Visit& v, const Entry& e, const Json& row, Extras& extra) {
    const Json id = Store::id(e, row);
    const std::string here = href(e, id);
    const Json own = e.key == "dcim.devicetype" ? type_pictures(row, here) : Json::array();
    if (pictured(e) && v.store.viewer.can("view", v.store.cat.at("extras.imageattachment")))
        extra.tabs.push_back({{"label", "Images"}, {"href", here + "image-attachments/"}, {"count", pictures_of(v, e, id).count(v.store.db) + std::int64_t(own.size())}});
    if (v.req.path != here) return;
    Json shown = own;
    if (pictured(e)) for (const Json& p : picture_cards(v, pictures_of(v, e, id).rows(v.store.db, 12), here)) shown.push_back(p);
    if (e.key == "extras.imageattachment") shown = picture_cards(v, {row}, here), shown[0]["edit"] = shown[0]["delete"] = "";
    if (!shown.empty()) extra.bottom.push_back(v.text("_pictures.html", {{"pictures", shown}, {"title", e.key == "extras.imageattachment" ? "" : "Images"}, {"large", e.key == "extras.imageattachment"}}));
}

}  // namespace

bool may_see_file(Store& store, const std::string& name) {
    const bool attached = name.starts_with("image-attachments/");
    if (!attached && !name.starts_with("devicetype-images/")) return false;
    if (name.find('/', name.find('/') + 1) != std::string::npos) return false;  // one folder only, no "..", no way out
    Query q = store.visible(store.cat.at(attached ? "extras.imageattachment" : "dcim.devicetype"));
    const std::string p = q.param(name);
    q.where(attached ? "o.image = " + p : "(o.front_image = " + p + " OR o.rear_image = " + p + ")");
    const auto rows = q.rows(store.db, 1);
    if (rows.empty()) return false;
    if (!attached) return true;
    // A picture is only as public as the object it belongs to.
    const Entry* owner = store.cat.by_content_type(rows[0]["object_type_id"].get<std::int64_t>());
    return owner && !store.allowed(*owner, rows[0]["object_id"]).is_null();
}

void add_uploads(const Visit& v, const Entry& e, Json& input) {
    for (const Json& def : v.store.cat.serializer(e.serializer)) {
        if (def["class"] != "ImageField") continue;
        const std::string name = def["name"];
        if (v.req.has_param(name + "-clear")) input[name] = nullptr;
        if (const auto file = v.req.form.get_file(name); !file.filename.empty()) input[name] = upload(file.filename, file.content);
    }
}

Json form_data(Store& store, const Entry& e, const httplib::MultipartFormData& form, bool partial) {
    Json out = Json::object();
    for (const Json& def : store.cat.serializer(e.serializer)) {
        const std::string name = def["name"], cls = def["class"];
        if (def.value("read_only", false)) continue;
        if (form.has_file(name)) {
            const auto file = form.get_file(name);
            out[name] = upload(file.filename, file.content);
        } else if (form.has_field(name)) {
            const auto values = form.get_fields(name);
            if (def.value("many", false) || cls == "ListField") out[name] = values;
            else if (values.back().empty() && !def.contains("max_length") && (def.value("null", false) || !def.value("required", false))) {
                if (def.value("null", false)) out[name] = nullptr;  // an empty field means none
            } else out[name] = values.back();
        } else if (cls == "BooleanField" && !partial) out[name] = false;  // as browsers send a box that is not ticked
    }
    if (form.has_field("changelog_message")) out["changelog_message"] = form.get_field("changelog_message");
    return out;
}

extern const Part media_part;
const Part media_part{.page = pictures_page, .object = on_object};

}  // namespace nbx
