// Pages of the original that have another address here: a link from the original lands on the page that does the same.
#pragma once

namespace nbx {

struct Visit;
bool moved(Visit& v);  // true when it answered with a redirect (303, the query kept)

}  // namespace nbx
