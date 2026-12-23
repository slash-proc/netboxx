// Several objects from one form: names such as eth[0-3] or Gi1/0/[1-8,10].
#pragma once
#include "core/write.hpp"

namespace nbx {

std::vector<std::string> expand(const std::string& pattern, int base = 0);  // base 10 or 16: numbers only, as in addresses. Throws std::invalid_argument
std::vector<std::string> listed_values(const std::string& list, int base = 0);  // "100,200-203": each number of a list, as text. Throws std::invalid_argument
bool comes_in_numbers(const Entry& e);                                      // whether its add form takes such patterns
std::vector<Json> several(const Entry& e, const Json& input);               // one input per object; throws Rejected

struct Visit;
Ids chosen_ids(Visit& v, const Entry& e, std::string_view action);          // what is ticked on a list, as far as the person may do this with it

Query::Args list_filter(Visit& v);                                          // the filter of a list among the arguments of a request

}  // namespace nbx
