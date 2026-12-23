// The search over everything: which fields of which types count, and how much. The lower the weight, the better the match.
#pragma once
#include <span>
#include <string>
#include <vector>

#include "core/store.hpp"

namespace nbx {

struct SearchField { string_view name; int weight; };
struct SearchIndex { string_view type, category; std::span<const SearchField> fields; std::span<const string_view> attributes; };
std::span<const SearchIndex> search_indexes();

struct SearchHit {
    const Entry* e;
    const SearchIndex* index;
    std::int64_t id;
    std::string field;  // the best one that matches; "cf_..." for custom fields
    int weight;
    std::string value;  // its beginning
};

struct SearchWish {
    std::string text;
    std::string lookup = "icontains";  // or iexact, istartswith, iendswith, iregex
    std::vector<std::string> types;    // empty: all
};
inline constexpr size_t most_hits = 1000;

// Best first; one per object, only what the viewer may see. Throws BadRequest for an invalid regular expression or lookup.
std::vector<SearchHit> search_everything(Store& s, const SearchWish& wish);
std::string search_value(Store& s, const SearchHit& hit);  // all of the value

}  // namespace nbx
