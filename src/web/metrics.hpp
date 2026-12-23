// Prometheus text format 0.0.4 for /metrics. Counting is a few atomic adds per request; the gauges are read when asked.
#pragma once
#include <string>

#include "core/db.hpp"

namespace nbx::metrics {

enum class View { Api, Media, Page };

void count(const std::string& method, View view, int status, double seconds) noexcept;
std::string render(Db& db, const std::string& database);

}  // namespace nbx::metrics
