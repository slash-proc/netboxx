// Edit forms, built from the REST serializers (what can be written) and NetBox's form specs (order, labels, help).
// A submitted form is turned into the JSON a REST client would send, so both go through the same Writer.
//
// Values in an address preset the add form, under the names the form posts:
//   ?device=3&type=virtual          any field; relations by id, several with tags=1&tags=2
//   ?scope_type=dcim.site&scope_id=3
//   ?a_terminations=dcim.interface:12&b_terminations.type=dcim.frontport    cable ends, or just their type
//   ?cf_name=value                  custom fields
#pragma once
#include "core/store.hpp"
#include "core/write.hpp"

namespace nbx {

// The lines of choice sets, "value:label" and "value:colour": a colon inside a value or label is written "\:".
std::string colon_escaped(std::string s);
std::pair<std::string, std::string> pair_of(const std::string& line);  // a label is empty when the line has none

std::string why_text(const Rejected& why);  // the message of a refusal, without the JSON around it
bool editable(const Entry& e);  // has a form, and rules_for() does not refuse it

// Data for form.html. row is null when adding. given: preset values from the address (adding), or what was posted
// (after an error). errors: the body of a Rejected, or null.
Json form_page(Store& store, const Entry& e, const Json& row, const Query::Args& given, const Json& errors);
// When editing, only what differs from the stored object; an empty object means there is nothing to save.
Json form_input(Store& store, const Entry& e, const Json& row, const Query::Args& posted);  // throws Rejected
// A second object that a form makes (a tunnel's ends, a group's address) or the primary address it sets on a device or VM.
// Sent as "_extras": taken out of the input before the save, and done after it in the same transaction, each with the right
// for that object checked here (the user needs it too), and each in the change log.
Json take_extras(Json& input);
void save_extras(Writer& w, const Json& extras, std::int64_t id);  // throws Rejected

// Data for _picks.html: objects of one type to choose from, by "q" and the other arguments as filters.
Json picks(Store& store, const std::string& key, const Query::Args& args);

// Data for delete.html: what would go along with it, or why it cannot be deleted. Changes nothing.
Json delete_page(Store& store, const Entry& e, const Json& row);

}  // namespace nbx
