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

struct Paging {  // of a list, from "limit" and "offset"
    long limit = 0, offset = 0;  // no limit: everything
    long limit_for(std::int64_t total) const { return limit ? limit : std::max<long>(total, 1); }
    Json reply(const ApiRequest& r, std::int64_t total, const Json& results) const;
};
Paging paging(const Store& store, const ApiRequest& request);  // throws BadRequest

std::string arg(const Query::Args& args, string_view name);  // the last value of a parameter, or ""
Reply handle_api(Store& store, const Peppers& peppers, const ApiRequest& request);
Reply provision_token(const Catalog& cat, Db& db, const Peppers& peppers, const ApiRequest& request);  // name and password in, new token out

std::string new_request_id();             // a random UUID
std::string etag_of(const Json& row);     // or ""
std::string type_name(const Json& v);     // as Python calls it: "dict"
inline const std::string maintenance_text = "NetBox is currently operating in maintenance mode and is unable to perform write operations. Please try again later.";

}  // namespace nbx
