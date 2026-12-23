// Uploaded pictures: what they are by content, and the files kept beside the database in <database>.media/.
#pragma once
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "core/db.hpp"

namespace nbx {

constexpr std::size_t max_picture_bytes = 10 * 1024 * 1024;

struct Picture { std::string mime; int width = 0, height = 0; };
std::optional<Picture> read_picture(string_view bytes);  // nothing for files that are not pictures, such as SVG, or are damaged

// An uploaded file as a value for a Writer. The content is binary, which JSON text cannot express, so no request can forge one.
Json upload(const std::string& name, const std::string& content);
bool is_upload(const Json& v);

std::string media_folder(Db& db);
std::string media_type(const std::string& path);  // by content; "" if it should not be shown
std::string free_media_name(Db& db, const std::string& wanted);  // "folder/name.png", changed until nothing has it; "" if that is impossible
std::string valid_file_name(const std::string& name);            // "" if nothing is left

// Files a transaction made or no longer needs. Made ones vanish again unless keep() is called.
class Files {
public:
    Files() = default;
    Files(Files&& other) noexcept : made_(std::exchange(other.made_, {})), dropped_(std::exchange(other.dropped_, {})) {}
    Files& operator=(Files&&) = delete;
    ~Files();
    void write(Db& db, const std::string& name, const std::string& content);  // throws if it cannot
    void drop(const std::string& name) { if (!name.empty()) dropped_.push_back(name); }
    void keep(Db& db);  // after the commit: also deletes dropped files that no object uses

private:
    std::vector<std::string> made_, dropped_;
};

}  // namespace nbx
