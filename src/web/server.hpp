#pragma once
#include <string>

namespace nbx {
struct ServerOptions {
    std::string database;
    std::string root = ".";  // holds spec/ and web/
};
int serve(const ServerOptions& options);  // as core/settings.hpp says
}  // namespace nbx
