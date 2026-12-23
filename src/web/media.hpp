// Uploaded pictures on pages and in the REST API.
#pragma once
#include "web/visit.hpp"

namespace nbx {

bool may_see_file(Store& store, const std::string& name);  // "devicetype-images/front.png"
void add_uploads(const Visit& v, const Entry& e, Json& input);  // the files of a submitted form
// What a REST request sent as a form means, as JSON.
Json form_data(Store& store, const Entry& e, const httplib::MultipartFormData& form, bool partial);

}  // namespace nbx
