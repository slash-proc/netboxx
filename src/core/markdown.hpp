// Markdown to HTML that is safe to put into a page: HTML in the text is shown as text, and links only go where allowed.
#pragma once
#include <string>
#include <vector>

namespace nbx {

std::string escape_html(std::string_view text);
bool safe_link(const std::string& url, const std::vector<std::string>& schemes);  // an address on this site, or one with an allowed scheme

// Headings, lists, tables, quotes, code, definitions, emphasis, links and pictures of this site.
std::string markdown_html(const std::string& text, const std::vector<std::string>& schemes = {"http", "https", "mailto"});

}  // namespace nbx
