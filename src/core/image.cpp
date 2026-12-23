#include "core/image.hpp"

#include <algorithm>
#include <array>
#include <filesystem>
#include <format>
#include <fstream>

#include "core/auth.hpp"

namespace nbx {
namespace fs = std::filesystem;
namespace {

// Numbers inside a file; reading past the end gives nothing.
struct Bytes {
    string_view s;
    struct End {};
    std::uint32_t at(size_t i) const { return i < s.size() ? static_cast<unsigned char>(s[i]) : throw End{}; }
    std::uint32_t big16(size_t i) const { return at(i) << 8 | at(i + 1); }
    std::uint32_t big32(size_t i) const { return big16(i) << 16 | big16(i + 2); }
    std::uint32_t little16(size_t i) const { return at(i) | at(i + 1) << 8; }
    std::uint32_t little32(size_t i) const { return little16(i) | little16(i + 2) << 16; }
    bool has(size_t i, string_view text) const { return i <= s.size() && s.substr(i).starts_with(text); }
};

std::uint32_t crc(string_view s) {
    static const auto table = [] {
        std::array<std::uint32_t, 256> t{};
        for (std::uint32_t n = 0; n < 256; ++n) {
            std::uint32_t c = n;
            for (int k = 0; k < 8; ++k) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[n] = c;
        }
        return t;
    }();
    std::uint32_t c = ~0u;
    for (unsigned char x : s) c = table[(c ^ x) & 0xFF] ^ (c >> 8);
    return ~c;
}

using Size = std::pair<std::uint32_t, std::uint32_t>;

Size png(const Bytes& b) {
    for (size_t i = 8;;) {  // every part must be whole
        const std::uint32_t length = b.big32(i);
        if (length > b.s.size() || i + 12 + length > b.s.size() || crc(b.s.substr(i + 4, length + 4)) != b.big32(i + 8 + length)) return {};
        if (b.has(i + 4, "IEND")) return {b.big32(16), b.big32(20)};
        i += 12 + length;
    }
}
Size jpeg(const Bytes& b) {
    for (size_t i = 2;;) {
        while (b.at(i) != 0xFF) ++i;
        while (b.at(i) == 0xFF) ++i;
        const std::uint32_t mark = b.at(i++);
        if (mark == 0xDA || mark == 0xD9) return {};
        if (mark == 0x01 || (mark >= 0xD0 && mark <= 0xD8)) continue;
        if (mark >= 0xC0 && mark <= 0xCF && mark != 0xC4 && mark != 0xC8 && mark != 0xCC) return {b.big16(i + 5), b.big16(i + 3)};
        i += b.big16(i);
    }
}
Size webp(const Bytes& b) {
    const auto three = [&](size_t i) { return b.little16(i) | b.at(i + 2) << 16; };
    if (b.has(12, "VP8X")) return {three(24) + 1, three(27) + 1};
    if (b.has(12, "VP8L")) return {(b.little32(21) & 0x3FFF) + 1, (b.little32(21) >> 14 & 0x3FFF) + 1};
    if (b.has(12, "VP8 ")) return {b.little16(26) & 0x3FFF, b.little16(28) & 0x3FFF};
    return {};
}
Size bmp(const Bytes& b) {
    if (b.little32(14) == 12) return {b.little16(18), b.little16(20)};
    const auto height = std::int32_t(b.little32(22));
    return {b.little32(18), std::uint32_t(height < 0 ? -std::int64_t(height) : height)};
}
Size tiff(const Bytes& b) {
    const bool little = b.at(0) == 'I';
    const auto n16 = [&](size_t i) { return little ? b.little16(i) : b.big16(i); };
    const auto n32 = [&](size_t i) { return little ? b.little32(i) : b.big32(i); };
    const size_t list = n32(4);
    Size out;
    for (size_t k = 0; k < n16(list); ++k) {
        const size_t e = list + 2 + 12 * k;
        if (n16(e) == 256 || n16(e) == 257) (n16(e) == 256 ? out.first : out.second) = n16(e + 2) == 3 ? n16(e + 8) : n32(e + 8);
    }
    return out;
}
Size avif(const Bytes& b) {  // the largest picture inside
    Size out;
    for (size_t i = b.s.find("ispe"); i != string_view::npos; i = b.s.find("ispe", i + 4))
        if (const Size s{b.big32(i + 8), b.big32(i + 12)}; std::uint64_t(s.first) * s.second > std::uint64_t(out.first) * out.second) out = s;
    return out;
}

bool used(Db& db, const std::string& name) {
    return !db.scalar("SELECT 1 FROM extras_imageattachment WHERE image = ?1 UNION ALL SELECT 1 FROM dcim_devicetype WHERE front_image = ?1 OR rear_image = ?1 LIMIT 1", {name}).is_null();
}

}  // namespace

std::optional<Picture> read_picture(string_view bytes) {
    const Bytes b{bytes};
    const auto is = [&](const char* mime, Size s) -> std::optional<Picture> {
        constexpr std::uint64_t most = 178956970;  // what Pillow takes for a bomb
        if (!s.first || !s.second || s.first > 1000000 || s.second > 1000000 || std::uint64_t(s.first) * s.second > most) return {};
        return Picture{mime, int(s.first), int(s.second)};
    };
    try {
        if (b.has(0, "\x89PNG\r\n\x1a\n")) return is("image/png", png(b));
        if (b.has(0, "\xFF\xD8\xFF")) return is("image/jpeg", jpeg(b));
        if (b.has(0, "GIF87a") || b.has(0, "GIF89a")) return is("image/gif", {b.little16(6), b.little16(8)});
        if (b.has(0, "RIFF") && b.has(8, "WEBP")) return is("image/webp", webp(b));
        if (b.has(0, "BM")) return is("image/bmp", bmp(b));
        if (b.has(0, string_view("II*\0", 4)) || b.has(0, string_view("MM\0*", 4))) return is("image/tiff", tiff(b));
        if (b.has(4, "ftypavif") || b.has(4, "ftypavis") || (b.has(4, "ftypmif1") && b.s.substr(0, 64).contains("avif"))) return is("image/avif", avif(b));
    } catch (const Bytes::End&) {}
    return {};
}

Json upload(const std::string& name, const std::string& content) {
    std::string base = name.substr(name.find_last_of("/\\") + 1);
    return {{"name", base}, {"content", Json::binary({content.begin(), content.end()})}};
}
bool is_upload(const Json& v) { return v.is_object() && v.contains("content") && v["content"].is_binary(); }

std::string media_folder(Db& db) { return db.query("PRAGMA database_list")[0]["file"].get<std::string>() + ".media/"; }

std::string media_type(const std::string& path) {
    std::error_code ignored;
    if (fs::symlink_status(path, ignored).type() != fs::file_type::regular) return "";  // links and folders are never served
    std::ifstream in(path, std::ios::binary);
    const std::string all{std::istreambuf_iterator<char>(in), {}};
    const auto p = read_picture(all);
    return p ? p->mime : "";
}

std::string valid_file_name(const std::string& name) {
    const auto a = name.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    std::string out;
    for (unsigned char c : name.substr(a, name.find_last_not_of(" \t\r\n") - a + 1))
        if (c == ' ') out += '_';
        else if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c >= 0x80) out += char(c);
    return out == "." || out == ".." ? "" : out;
}

std::string free_media_name(Db& db, const std::string& wanted) {
    const std::string folder = media_folder(db);
    const auto slash = wanted.find_last_of('/') + 1, dot = wanted.find_last_of('.');
    const std::string end = dot == std::string::npos || dot <= slash ? "" : wanted.substr(dot);
    std::string stem = wanted.substr(0, wanted.size() - end.size()), name = wanted;
    const auto letters = [](const std::string& s) { return size_t(std::ranges::count_if(s, [](char c) { return (c & 0xC0) != 0x80; })); };
    while (letters(name) > 100 || fs::exists(folder + name) || used(db, name)) {
        name = stem + "_" + random_text(7) + end;
        while (letters(name) > 100) {
            while (stem.size() > slash && (stem.back() & 0xC0) == 0x80) stem.pop_back();
            if (stem.size() <= slash) return "";
            stem.pop_back();
            name = stem + "_" + random_text(7) + end;
        }
    }
    return name;
}

Files::~Files() {
    std::error_code ignored;
    for (const auto& path : made_) fs::remove(path, ignored);
}

void Files::write(Db& db, const std::string& name, const std::string& content) {
    const fs::path path = media_folder(db) + name;
    fs::create_directories(path.parent_path());
    fs::permissions(media_folder(db), fs::perms::owner_all);  // as private as the database
    made_.push_back(path);
    std::ofstream out(path, std::ios::binary);
    out << content;
    out.close();
    if (!out) throw std::runtime_error("cannot write " + path.string());
}

void Files::keep(Db& db) {
    made_.clear();
    std::error_code ignored;
    for (const auto& name : std::exchange(dropped_, {}))
        if (!name.contains("..") && !used(db, name)) fs::remove(media_folder(db) + name, ignored);
}

}  // namespace nbx
