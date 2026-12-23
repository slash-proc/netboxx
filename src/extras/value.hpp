// Values as Python has them, for templates: they print, compare, add up and fail the way template authors expect.
#pragma once
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

#include "core/db.hpp"

namespace nbx::py {

struct Error : std::runtime_error {  // a Python exception
    Error(std::string type, const std::string& message, int line = 0, bool of_template = false) : std::runtime_error(message), type(std::move(type)), line(line), of_template(of_template) {}
    std::string type, source{}, trace{};  // source: the template it happened in, if it has a name
    int line;
    bool of_template;  // one of Jinja's own, whose place is told
};
[[noreturn]] void fail(const char* type, const std::string& message);

// What one rendering may use up. Everything below counts against the current one.
struct Budget {
    std::int64_t steps = 20'000'000, bytes = 1'000'000'000;
    std::chrono::steady_clock::time_point until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    int depth = 0;
    std::vector<std::function<void()>> cleanup;  // breaks circles of values that hold each other
};
extern thread_local Budget* budget;
void step(std::int64_t n = 1);
void spend(size_t bytes);  // also refuses single values that are too large
struct Deeper { Deeper(); ~Deeper(); };  // guards the stack

using Int = __int128;
class Value;
using Values = std::vector<Value>;
struct Decimal { Int digits = 0; int places = 0; };
struct Seq;
struct Dict;
struct Object;
struct Missing;  // Jinja's Undefined
struct Args;
using Call = std::function<Value(Args&)>;

class Value {
public:
    struct Text { std::shared_ptr<const std::string> s; bool safe; };
    Value() = default;  // None
    Value(std::nullptr_t) {}
    Value(bool b) : v(b) {}
    template <class T> requires(std::is_integral_v<T> && !std::is_same_v<T, bool>) Value(T n) : v(Int(n)) {}
    Value(Int n) : v(n) {}
    Value(double d) : v(d) {}
    Value(Decimal d) : v(d) {}
    Value(std::string s, bool safe = false);
    Value(const char* s) : Value(std::string(s)) {}
    Value(string_view s) : Value(std::string(s)) {}
    Value(std::shared_ptr<Seq> s) : v(std::move(s)) {}
    Value(std::shared_ptr<Dict> d) : v(std::move(d)) {}
    Value(std::shared_ptr<const Missing> m) : v(std::move(m)) {}
    template <class T> requires(std::is_base_of_v<Object, T>) Value(std::shared_ptr<T> o) : v(std::shared_ptr<Object>(std::move(o))) {}

    bool none() const { return v.index() == 0; }
    bool boolean() const { return v.index() == 1; }
    bool integer() const { return v.index() == 2 || boolean(); }
    bool floating() const { return v.index() == 3; }
    bool decimal() const { return v.index() == 4; }
    bool number() const { return integer() || floating() || decimal(); }
    bool text() const { return v.index() == 5; }
    bool safe() const { return text() && std::get<5>(v).safe; }
    const Missing* missing() const { return v.index() == 9 ? std::get<9>(v).get() : nullptr; }

    Int as_int() const { return boolean() ? Int(std::get<1>(v)) : std::get<2>(v); }
    double as_double() const;  // of a number
    Decimal as_decimal() const { return decimal() ? std::get<4>(v) : Decimal{as_int(), 0}; }
    const std::string& as_text() const { return *std::get<5>(v).s; }
    Seq* seq() const { return v.index() == 6 ? std::get<6>(v).get() : nullptr; }
    Dict* dict() const { return v.index() == 7 ? std::get<7>(v).get() : nullptr; }
    Object* object() const { return v.index() == 8 ? std::get<8>(v).get() : nullptr; }
    template <class T> T* as() const { return dynamic_cast<T*>(object()); }
    template <class T> std::shared_ptr<T> held() const { return v.index() == 8 ? std::dynamic_pointer_cast<T>(std::get<8>(v)) : nullptr; }

private:
    std::variant<std::monostate, bool, Int, double, Decimal, Text, std::shared_ptr<Seq>, std::shared_ptr<Dict>, std::shared_ptr<Object>, std::shared_ptr<const Missing>> v;
};

struct Seq {
    enum Kind { List, Tuple, Keys, Items, DictValues, Range, Generator } kind = List;
    Values v;
    std::string text = {};       // how a range or a generator prints
    size_t at = 0;               // a generator can be gone through once
    std::vector<std::string> names = {};  // of a named tuple's parts
    Seq(Kind k, Values items);
    ~Seq();
    Seq(const Seq&) = delete;
};
struct Dict {
    std::vector<std::pair<Value, Value>> items;
    Dict() = default;
    ~Dict();
    Dict(const Dict&) = delete;
    Value* find(const Value& key);
    void set(const Value& key, Value v);
    bool erase(const Value& key);
    void clear() { items.clear(), index_.clear(); }

private:
    std::unordered_map<std::string, size_t> index_;
};

struct Missing {
    enum Kind { Plain, Chainable, Debug, Strict } kind = Plain;
    std::string hint, name, owner;  // owner: "dict object", when an attribute is missing
    std::string shown_owner = {};   // for Debug
    bool element = false;           // a missing item rather than a name
    const char* error = "UndefinedError";
    std::string message() const;
    [[noreturn]] void fail() const;
};

struct Args {
    Values list;
    std::vector<std::pair<std::string, Value>> named = {};
};
// Puts arguments in the order of a function's parameters, as Python does; nothing where none was given.
struct Bound {
    std::vector<std::optional<Value>> v;
    bool has(size_t i) const { return v[i].has_value(); }
    Value get(size_t i, Value fallback = {}) const { return v[i] ? *v[i] : fallback; }
};
Bound bind(Args& a, const std::string& function, const std::vector<const char*>& names, size_t required = 0);

struct Object : std::enable_shared_from_this<Object> {  // anything with behaviour of its own
    virtual ~Object() = default;
    virtual std::string type() const = 0;                                       // its class, with the module: "dcim.models.sites.Site"
    virtual std::optional<Value> attribute(const std::string&) { return {}; }
    virtual std::optional<Value> item(const Value&) { return {}; }
    virtual bool callable() const { return false; }
    virtual bool refused() const { return false; }                              // changes data, so templates may not call it
    virtual Value call(Args&) { return {}; }
    virtual std::string repr();
    virtual std::string str() { return repr(); }
    virtual bool truth() { return true; }
    virtual std::optional<Values> iterate() { return {}; }
    virtual std::optional<size_t> length() { return {}; }
    virtual std::optional<bool> contains(const Value&) { return {}; }
    virtual std::optional<int> compare(const Value&) { return {}; }             // nothing: cannot be put in order
    virtual bool equals(const Value& other) { return other.object() == this; }
    virtual std::string key();                                                  // equal objects have equal keys
    virtual std::optional<Value> operate(string_view op, const Value& other, bool reversed) { return (void)op, (void)other, (void)reversed, std::nullopt; }
    virtual std::optional<Int> whole() { return {}; }                           // for int()
    virtual std::string format(const std::string& spec);
};
struct Function : Object {
    Function(std::string name, Call f, std::string owner = {}, bool refused = false) : name(std::move(name)), owner(std::move(owner)), f(std::move(f)), no(refused) {}
    std::string type() const override { return owner.empty() ? "function" : "builtin_function_or_method"; }
    bool callable() const override { return true; }
    bool refused() const override { return no; }
    Value call(Args& a) override { return f(a); }
    std::string repr() override;
    std::string name, owner;
    Call f;
    bool no;
};
Value function(std::string name, Call f, std::string owner = {});

Value list(Values v);
Value tuple(Values v);
Value generator(Values v, const std::string& name);
Value dict(std::vector<std::pair<Value, Value>> items = {});
Value from_json(const Json& j);

std::string class_name(const Value& v);         // "str", "dcim.models.sites.Site"
std::string short_name(const Value& v);         // "str", "Site"
std::string type_text(const Value& v);          // "str object", as Jinja's messages say it
std::string str(const Value& v);
std::string repr(const Value& v);
std::string quote_text(const std::string& s);       // repr of text
std::string float_text(double d);
std::string int_text(Int n);
std::string decimal_text(const Decimal& d);
bool truth(const Value& v);
bool equal(const Value& a, const Value& b);
int compare(const Value& a, const Value& b, const char* op = "<");  // -1, 0, 1; 2 when neither (NaN)
bool less(const Value& a, const Value& b);
std::string key(const Value& v);                // of a dictionary; throws for lists and the like
Values iterate(const Value& v);                 // uses generators up
size_t length(const Value& v);
bool contains(const Value& where, const Value& what);
Value binary(string_view op, const Value& a, const Value& b);
Value negative(const Value& v);
std::optional<Value> item(const Value& v, const Value& index);                 // nothing: there is no such item
Value slice(const Value& v, const Value& from, const Value& to, const Value& by);
std::optional<Value> attribute(const Value& v, const std::string& name);        // not its items
Value percent(const Value& format, const Value& args);
std::string format_value(const Value& v, const std::string& spec);              // format(v, spec)
using Lookup = std::function<Value(const Value&, const std::string&, bool attribute)>;
std::string format_fields(const std::string& format, const Args& args, const Value* mapping, const Lookup& look, bool escape);
std::string escape(const Value& v);             // as HTML; ready-made HTML stays as it is
std::string escaped(const std::string& s);
Value add_text(const Value& a, const Value& b);  // minds ready-made HTML
Value join(const Value& between, const Values& parts);
Int to_int(const Value& v, int base = 10, bool given = false);  // int(); throws ValueError, TypeError
double to_float(const Value& v);
Value rounded(const Value& v, int places, bool given = true);
std::string to_json(const Value& v, int indent = -1);  // with sorted keys
std::string pretty(const Value& v);                    // pprint

// Text, by characters rather than bytes
std::u32string decode(const std::string& s);
std::string encode(const std::u32string& s);
size_t characters(const std::string& s);
bool is_ascii(const std::string& s);
std::string upper(const std::string& s);
std::string lower(const std::string& s);
std::string capitalized(const std::string& s);
std::string strip(const std::string& s, const std::optional<std::string>& chars = {}, int sides = 3);
std::vector<std::string> lines(const std::string& s, bool keep_ends = false);
std::string replace(const std::string& s, const std::string& a, const std::string& b, std::int64_t count = -1);
std::string padded(const std::string& s, std::int64_t width, char align, const std::string& fill = " ");
bool is_space(char32_t c);
bool is_word(char32_t c);

}  // namespace nbx::py
