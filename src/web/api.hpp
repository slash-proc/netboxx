// The REST API: one request in, one reply out. Knows nothing about sockets, so tests can call it directly.
#pragma once
#include <map>

#include <httplib.h>

#include "core/store.hpp"
#include "core/write.hpp"

namespace nbx {

struct ApiRequest {
    std::string method, path, body, base;  // base: "http://host:port", for links
    Query::Args args;
    std::string if_match;
    bool may_write = true;  // false for read-only tokens
    std::string accept = {}, content_type = {};
    const httplib::MultipartFormData* form = nullptr;  // fields and files, when sent that way
    std::string root = {}, database = {};              // as in Visit
};
struct Reply {
    int status = 200;
    Json body;                                   // null = no content
    std::map<std::string, std::string> headers = {};
    std::string type = {}, text = {};            // when type is given: this text instead of body
};

Reply handle_api(Store& store, const Peppers& peppers, const ApiRequest& request);
Reply provision_token(const Catalog& cat, Db& db, const Peppers& peppers, const ApiRequest& request);  // name and password in, new token out

std::string new_request_id();             // a random UUID
std::string etag_of(const Json& row);     // or ""
inline const std::string maintenance_text = "NetBox is currently operating in maintenance mode and is unable to perform write operations. Please try again later.";

}  // namespace nbx
