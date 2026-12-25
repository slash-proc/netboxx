#include "web/parts.hpp"

// One line each, so that two people adding one do not collide.
#define PARTS(X) \
    X(bulk_part) \
    X(import_part) \
    X(export_part) \
    X(ipam_part) \
    X(schema_part) \
    X(render_part) \
    X(sync_part) \
    X(elevation_part) \
    X(media_part) \
    X(device_part) \
    X(trace_part) \
    X(chassis_part) \
    X(personal_part) \
    X(system_part) \
    X(many_part) \
    X(scripts_page_part) \
    X(bulk_add_part) \
    X(cluster_devices_part) \
    X(openapi_part) \
    X(connections_part) \
    X(job_log_part) \
    X(plugins_part) \

namespace nbx {

#define DECLARE(name) extern const Part name;
PARTS(DECLARE)

const std::vector<Part>& parts() {
#define ITEM(name) name,
    static const std::vector<Part> all{PARTS(ITEM)};
    return all;
}

}  // namespace nbx
