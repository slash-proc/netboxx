// The signed-in person's own pages, and small things they share.
#pragma once
#include "web/parts.hpp"

namespace nbx {

std::int64_t unread_notices(Db& db, std::int64_t user);
std::string moment(const Json& time);  // 2026-12-22 14:05, or ""

// Pages of a list of our own, for _pages.html.
struct Pager { int size; std::int64_t offset; Json links; };
Pager pager(Visit& v, std::int64_t total);

bool account(Visit& v);  // /user/..., except for changing the password
void account_page(Visit& v, int status, const std::string& tab, const std::string& name);  // a template under the tabs of the account
void password_page(Visit& v, const Json& errors);                                          // errors: from change_password(), or null
void token_page(Visit& v, const std::string& secret);                                      // secret: of a new token, shown this once

std::string theme_cookie();  // the name of the cookie with "light" or "dark"; ports share cookies, so it has the port in it

}  // namespace nbx
