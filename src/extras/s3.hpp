// Amazon S3 and compatible servers: requests signed with Signature Version 4, and the answers to listing and reading objects.
#pragma once
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace nbx {

using Headers = std::vector<std::pair<std::string, std::string>>;  // names in lower case

std::string uri_encode(const std::string& text, bool keep_slashes);  // percent-encoding as paths and signatures want it
// The Authorization value of a GET. Path and query are sent as they are (already encoded); when is like 20150830T123600Z.
std::string sign_v4(const std::string& path, const std::string& query, Headers headers, const std::string& payload_hash, const std::string& access, const std::string& secret,
                    const std::string& region, const std::string& when);

struct Listing {  // one page of ListObjectsV2
    struct Item { std::string key; std::uintmax_t size = 0; };
    std::vector<Item> items;
    std::string next;  // the token of the next page, if truncated
    bool truncated = false;
};
Listing parse_listing(const std::string& xml);            // throws std::runtime_error, also with S3's own error answers
std::string s3_error(int status, const std::string& xml);  // what to say about an answer that is not a success; never a secret

}  // namespace nbx
