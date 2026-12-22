#include "web/parts.hpp"

namespace nbx {

extern const Part bulk_part, ipam_part, schema_part, render_part, sync_part, elevation_part, media_part, device_part, personal_part, system_part;

const std::vector<Part>& parts() {
    static const std::vector<Part> all{bulk_part, ipam_part, schema_part, render_part, sync_part, elevation_part, media_part, device_part, personal_part, system_part};
    return all;
}

}  // namespace nbx
