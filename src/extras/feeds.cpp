#include "extras/feeds.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>

#include <arpa/inet.h>
#include <netdb.h>

#include <httplib.h>

#include "core/settings.hpp"
#include "extras/events.hpp"

namespace nbx {
namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

constexpr size_t most_bytes = 4 << 20, most_feeds = 200, most_items = 1000;
constexpr int at_once = 2;

struct Kept { Feed feed; Clock::time_point until{}; bool busy = false; };
struct State {
    std::mutex lock;
    std::condition_variable changed;
    std::map<std::string, Kept> feeds;
    std::set<int> sockets;
    int running = 0;
    bool stop = false;
};
State& state() {  // never destroyed: a thread stuck looking up a name may outlive everything else
    static State& s = *new State;
    return s;
}

void put_utf8(std::string& out, unsigned long c) {
    if (c == 0 || c > 0x10FFFF || (c >= 0xD800 && c < 0xE000)) c = 0xFFFD;
    if (c < 0x80) out += char(c);
    else if (c < 0x800) out += char(0xC0 | c >> 6), out += char(0x80 | (c & 63));
    else if (c < 0x10000) out += char(0xE0 | c >> 12), out += char(0x80 | (c >> 6 & 63)), out += char(0x80 | (c & 63));
    else out += char(0xF0 | c >> 18), out += char(0x80 | (c >> 12 & 63)), out += char(0x80 | (c >> 6 & 63)), out += char(0x80 | (c & 63));
}

std::string decoded(string_view s) {
    static const std::map<string_view, string_view> names{{"amp", "&"}, {"lt", "<"}, {"gt", ">"}, {"quot", "\""}, {"apos", "'"}, {"nbsp", " "}, {"ndash", "–"}, {"mdash", "—"}, {"hellip", "…"},
                                                          {"rsquo", "’"}, {"lsquo", "‘"}, {"rdquo", "”"}, {"ldquo", "“"}};
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        const auto end = s[i] == '&' ? s.substr(0, i + 12).find(';', i) : std::string::npos;
        if (end == std::string::npos) { out += s[i]; continue; }
        const string_view name = s.substr(i + 1, end - i - 1);
        if (name.starts_with('#')) {
            const bool hex = name.size() > 1 && (name[1] == 'x' || name[1] == 'X');
            put_utf8(out, std::strtoul(std::string(name.substr(hex ? 2 : 1)).c_str(), nullptr, hex ? 16 : 10));
        } else if (const auto known = names.find(name); known != names.end()) out += known->second;
        else { out += '&'; continue; }
        i = end;
    }
    return out;
}

// HTML as one line of plain text.
std::string plain(const std::string& html, size_t most) {
    std::string bare, out;
    for (size_t i = 0; i < html.size(); ++i) {
        const bool tag = html[i] == '<' && i + 1 < html.size() && (std::isalpha(static_cast<unsigned char>(html[i + 1])) || html[i + 1] == '/' || html[i + 1] == '!');
        if (!tag) { bare += html[i]; continue; }
        bare += ' ';
        if ((i = html.find('>', i)) == std::string::npos) break;
    }
    for (const char c : decoded(bare)) {
        if (static_cast<unsigned char>(c) > 32) out += c;
        else if (!out.empty() && out.back() != ' ') out += ' ';
    }
    if (out.ends_with(' ')) out.pop_back();
    if (out.size() <= most) return out;
    while (most && (out[most] & 0xC0) == 0x80) --most;
    return out.substr(0, most) + "…";
}

std::string as_utf8(const std::string& s) {
    try { (void)Json(s).dump(); return s; } catch (const Json::exception&) {}
    std::string out;
    for (const char c : s) put_utf8(out, static_cast<unsigned char>(c));  // then it is most likely Latin-1
    return out;
}

std::string attribute(const std::string& tag, const std::string& name) {
    for (size_t at = tag.find(name); at != std::string::npos; at = tag.find(name, at + 1)) {
        size_t i = at + name.size();
        if (!at || !std::isspace(static_cast<unsigned char>(tag[at - 1]))) continue;
        while (i < tag.size() && std::isspace(static_cast<unsigned char>(tag[i]))) ++i;
        if (i >= tag.size() || tag[i++] != '=') continue;
        while (i < tag.size() && std::isspace(static_cast<unsigned char>(tag[i]))) ++i;
        if (i >= tag.size() || (tag[i] != '"' && tag[i] != '\'')) continue;
        const auto end = tag.find(tag[i], i + 1);
        return end == std::string::npos ? "" : decoded(tag.substr(i + 1, end - i - 1));
    }
    return "";
}

std::string web_link(const std::string& url) {
    const std::string s = plain(url, 4000);
    return s.starts_with("https://") || s.starts_with("http://") ? s : "";
}

}  // namespace

// The address to connect to. Every address of the name has to be public: the answer may change with the next question, so
// the connection goes to the one returned here, not to the name.
std::string checked_address(const std::string& host) {
    addrinfo hints{}, *found = nullptr;
    hints.ai_socktype = SOCK_STREAM;
    if (::getaddrinfo(host.c_str(), nullptr, &hints, &found) != 0 || !found) throw std::runtime_error("There is no server named " + host + ".");
    const std::unique_ptr<addrinfo, decltype(&::freeaddrinfo)> hold(found, ::freeaddrinfo);
    std::string first;
    for (const addrinfo* a = found; a; a = a->ai_next) {
        char ip[NI_MAXHOST];
        if (::getnameinfo(a->ai_addr, a->ai_addrlen, ip, sizeof ip, nullptr, 0, NI_NUMERICHOST) != 0) continue;
        if (!settings().private_feeds && !public_address(ip)) throw std::runtime_error("Servers on internal networks are not allowed here.");
        if (first.empty() || (a->ai_family == AF_INET && first.contains(':'))) first = ip;  // IPv6 does not work everywhere
    }
    if (first.empty()) throw std::runtime_error("There is no server named " + host + ".");
    return first;
}

namespace {

Json fetch(const std::string& url, int timeout) {
    State& s = state();
    WebAddress to = web_address(url);
    for (int hops = 0; hops < 6; ++hops) {
        httplib::Client client(to.origin);
        if (!client.is_valid()) throw std::runtime_error("This address cannot be used.");
        client.set_hostname_addr_map({{client.host(), checked_address(client.host())}});
        client.set_connection_timeout(timeout), client.set_read_timeout(timeout), client.set_write_timeout(timeout);
        client.set_max_timeout(std::chrono::seconds(timeout));
        client.set_keep_alive(false), client.set_follow_location(false), client.set_path_encode(false), client.set_decompress(false);
        int socket = -1;
        client.set_socket_options([&](socket_t made) {
            const std::lock_guard hold(s.lock);
            s.sockets.insert(socket = made);
            if (s.stop) ::shutdown(made, SHUT_RDWR);
        });
        httplib::Request req;
        req.method = "GET", req.path = to.path;
        req.headers = {{"User-Agent", "netbox-cxx"}, {"Accept", "application/rss+xml, application/atom+xml, application/xml, text/xml;q=0.9"}};
        if (to.has_user) req.headers.insert(httplib::make_basic_authentication_header(to.user, to.password));
        int status = 0;
        std::string body, location;
        req.response_handler = [&](const httplib::Response& r) { return status = r.status, location = r.get_header_value("Location"), true; };
        req.content_receiver = [&](const char* data, size_t n, size_t, size_t) { return body.append(data, std::min(n, most_bytes + 1 - body.size())), body.size() <= most_bytes; };
        httplib::Response res;
        httplib::Error error = httplib::Error::Success;
        const bool sent = client.send(req, res, error);
        {
            const std::lock_guard hold(s.lock);
            s.sockets.erase(socket);
        }
        if (body.size() > most_bytes) throw std::runtime_error("This feed is too long.");
        if (!sent) throw std::runtime_error("No answer from " + to.origin.substr(to.origin.find("//") + 2) + ".");
        if (status >= 300 && status < 400 && !location.empty()) { to = redirected(to, location); continue; }
        if (status < 200 || status > 299) throw std::runtime_error("The feed's server answered with status " + std::to_string(status) + ".");
        return parse_feed(body);
    }
    throw std::runtime_error("Too many redirects.");
}

void work(std::string url, int timeout, int keep) {
    Feed feed;
    try {
        feed.items = fetch(url, timeout), feed.state = Feed::Ready;
    } catch (const std::exception& why) { feed.state = Feed::Failed, feed.error = why.what(); }
    State& s = state();
    const std::lock_guard hold(s.lock);
    Kept& kept = s.feeds[url];
    // A feed that worked before stays in view while its server is away.
    if (feed.state == Feed::Ready || kept.feed.state != Feed::Ready) kept.feed = std::move(feed), kept.until = Clock::now() + (kept.feed.state == Feed::Ready ? std::chrono::seconds(keep) : 60s);
    else kept.until = Clock::now() + 60s;
    kept.busy = false, --s.running;
    s.changed.notify_all();
}

}  // namespace

bool public_address(const std::string& ip) {
    std::uint8_t b[16];
    if (::inet_pton(AF_INET, ip.c_str(), b) == 1) {
        const auto in = [&](std::uint32_t net, int length) { return ((std::uint32_t(b[0]) << 24 | b[1] << 16 | b[2] << 8 | b[3]) ^ net) >> (32 - length) == 0; };
        return !(in(0x00000000, 8) || in(0x0A000000, 8) || in(0x64400000, 10) || in(0x7F000000, 8) || in(0xA9FE0000, 16) || in(0xAC100000, 12) || in(0xC0000000, 24) || in(0xC0000200, 24) ||
                 in(0xC0586300, 24) || in(0xC0A80000, 16) || in(0xC6120000, 15) || in(0xC6336400, 24) || in(0xCB007100, 24) || in(0xE0000000, 3));
    }
    if (::inet_pton(AF_INET6, ip.c_str(), b) != 1) return false;  // also those with a zone, which are link-local
    if ((b[0] & 0xE0) != 0x20) return false;                      // global addresses are 2000::/3; this leaves out ::1, mapped IPv4, NAT64, fc00::/7, fe80::/10 and ff00::/8
    const unsigned first = b[0] << 8 | b[1], second = b[2] << 8 | b[3];
    return !(first == 0x2002 || (first == 0x2001 && (second < 0x200 || second == 0xDB8)) || (first == 0x3FFF && second < 0x1000));  // tunnels that carry an IPv4 address, and examples
}

Json parse_feed(const std::string& given) {
    const std::string xml = as_utf8(given);
    Json items = Json::array();
    std::string part, text;   // the child of an item being read, and what it says so far
    int depth = 0, item = 0;  // item: the depth of the one being read
    bool known = false;
    std::map<std::string, std::string> found;
    for (size_t i = 0; i < xml.size() && items.size() < most_items;) {
        const auto open = std::min(xml.find('<', i), xml.size());
        if (!part.empty()) text += decoded(string_view(xml).substr(i, open - i));
        if (open == xml.size()) break;
        const auto skip = [&](const char* start, const char* end) {
            if (xml.compare(open, std::strlen(start), start) != 0) return false;
            const auto close = xml.find(end, open + std::strlen(start));
            i = close == std::string::npos ? xml.size() : close + std::strlen(end);
            return true;
        };
        if (skip("<!--", "-->") || skip("<?", "?>")) continue;
        if (skip("<![CDATA[", "]]>")) {
            if (!part.empty() && i >= open + 12) text += xml.substr(open + 9, i - open - 12);
            continue;
        }
        if (skip("<!", ">")) continue;
        size_t end = open + 1;
        for (char quote = 0; end < xml.size() && (quote || xml[end] != '>'); ++end) {
            if (quote) quote = xml[end] == quote ? 0 : quote;
            else if (xml[end] == '"' || xml[end] == '\'') quote = xml[end];
        }
        const std::string tag = xml.substr(open + 1, end - open - 1);
        i = std::min(end + 1, xml.size());
        const bool closing = tag.starts_with('/'), alone = tag.ends_with('/');
        const std::string name = tag.substr(closing, tag.find_first_of(" \t\r\n/", closing) - closing);
        if (!closing) {
            ++depth;
            if (depth == 1 && name != "rss" && name != "feed" && name != "rdf:RDF") break;
            known = true;
            if (!item && (name == "item" || name == "entry") && !alone) item = depth, found.clear();
            else if (item && depth == item + 1) {
                part = name, text.clear();
                if (name == "link")
                    if (const std::string to = attribute(tag, "href"), rel = attribute(tag, "rel"); !to.empty() && (rel.empty() || rel == "alternate")) found.emplace("link", to);
            }
        }
        if (!closing && !alone) continue;
        if (item && depth == item + 1 && !part.empty()) {
            if (!text.empty()) found.emplace(part, text);
            part.clear();
        }
        if (item && depth == item) {
            const auto first = [&](std::initializer_list<const char*> names) {
                for (const char* n : names)
                    if (const auto it = found.find(n); it != found.end()) return it->second;
                return std::string();
            };
            const std::string date = plain(first({"published", "pubDate", "updated", "dc:date"}), 40), title = plain(first({"title"}), 300);
            items.push_back({{"title", title.empty() ? "Untitled" : title}, {"href", web_link(first({"link"}))}, {"text", plain(first({"summary", "description", "content"}), 240)},
                             {"when", date.contains(',') ? date.substr(date.find(',') + 2, date.size() > 16 ? 11 : std::string::npos) : date.substr(0, 10)}});
            item = 0;
        }
        if (--depth < 0) break;
    }
    if (!known) throw std::runtime_error("There is no feed at this address.");
    return items;
}

Feed read_feed(const std::string& url, int timeout, int keep) {
    State& s = state();
    const std::lock_guard hold(s.lock);
    const auto now = Clock::now();
    if (s.feeds.size() >= most_feeds && !s.feeds.contains(url)) std::erase_if(s.feeds, [&](const auto& f) { return !f.second.busy && f.second.until < now; });
    if (s.feeds.size() >= most_feeds && !s.feeds.contains(url)) return {Feed::Failed, "Too many feeds are in use.", Json::array()};
    Kept& kept = s.feeds[url];
    if (!kept.busy && kept.until <= now && s.running < at_once && !s.stop) {
        kept.busy = true, ++s.running;
        try { std::thread(work, url, timeout, keep).detach(); } catch (const std::system_error&) { kept.busy = false, --s.running; }
    }
    return kept.feed;
}

void stop_feeds() {
    State& s = state();
    std::unique_lock hold(s.lock);
    s.stop = true;
    for (const int socket : s.sockets) ::shutdown(socket, SHUT_RDWR);
    s.changed.wait_for(hold, 3s, [&] { return !s.running; });
}

}  // namespace nbx
