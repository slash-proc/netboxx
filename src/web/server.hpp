#pragma once
#include <string>

namespace nbx {
struct ServerOptions {
    std::string database;
    std::string root = ".";  // holds spec/ and web/
    int port = 8001;
};
int serve(const ServerOptions& options);
}  // namespace nbx
