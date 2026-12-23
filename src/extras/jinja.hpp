// Jinja templates: the language as Jinja 3.1 has it in its sandbox. Templates cannot reach files, programs or anything not handed to
// them, and what one rendering may use up is limited (see py::Budget).
#pragma once
#include <map>
#include <set>

#include "extras/value.hpp"

namespace nbx::jinja {

using py::Args;
using py::Value;
using py::Values;

struct Engine;
using Filter = Value (*)(Engine&, const Value&, Args&);
using Test = bool (*)(Engine&, const Value&, Args&);

struct Options {
    bool autoescape = false, trim_blocks = false, lstrip_blocks = false, keep_trailing_newline = false, debug = false;
    std::string block_start = "{%", block_end = "%}", variable_start = "{{", variable_end = "}}", comment_start = "{#", comment_end = "#}";
    std::string line_statement, line_comment, newline = "\n";
    py::Missing::Kind undefined = py::Missing::Plain;
    std::string name = {};                                                       // of the template itself, when others can refer to it
    std::function<std::optional<std::string>(const std::string&)> load = {};     // other templates, by name
    std::map<std::string, Filter> filters = {};                                  // further ones
    std::function<Value(const std::string&)> environment = {};                   // what the "env" filter gives
};
Options options_from(const Json& environment_params);  // ignores what is not allowed; throws py::Error for what cannot work

using Context = std::vector<std::pair<std::string, Value>>;
std::string render(const std::string& source, const Context& context, const Options& options = {});  // throws py::Error
void check(const std::string& source, const Options& options = {});                                  // syntax only
std::string error_text(const py::Error& e, bool debug = false);                                      // as NetBox reports it

struct Engine {  // what filters and tests need
    virtual ~Engine() = default;
    virtual Value attribute(const Value& v, const std::string& name) = 0;  // "a.b": undefined when there is none
    virtual Value item(const Value& v, const Value& index) = 0;            // "a[b]"
    virtual Value undefined(const std::string& hint) = 0;
    virtual Value filter(const std::string& name, const Value& v, Args& args) = 0;
    virtual bool test(const std::string& name, const Value& v, Args& args) = 0;
    virtual Value call(const Value& f, Args& args) = 0;
    bool autoescape = false;
    const Options* options = nullptr;
};
const std::map<std::string, Filter>& filters();
const std::map<std::string, Test>& tests();

}  // namespace nbx::jinja
