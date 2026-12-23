#include "extras/value.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <format>

namespace nbx::py {

thread_local Budget* budget = nullptr;
void fail(const char* type, const std::string& message) { throw Error(type, message); }

namespace {
constexpr size_t largest = 32 * 1024 * 1024;  // of one value

const char* const unsupported = "TypeError";
[[noreturn]] void bad_operands(string_view op, const Value& a, const Value& b) {
    const auto name = [](const Value& v) { return v.decimal() ? std::string("decimal.Decimal") : short_name(v); };
    fail(unsupported, std::format("unsupported operand type(s) for {}: '{}' and '{}'", op == "**" ? "** or pow()" : op, name(a), name(b)));
}
[[noreturn]] void too_large() { fail("OverflowError", "the number is too large"); }

Int add(Int a, Int b) { Int r; if (__builtin_add_overflow(a, b, &r)) too_large(); return r; }
Int subtract(Int a, Int b) { Int r; if (__builtin_sub_overflow(a, b, &r)) too_large(); return r; }
Int multiply(Int a, Int b) { Int r; if (__builtin_mul_overflow(a, b, &r)) too_large(); return r; }
Int floor_div(Int a, Int b) { const Int q = a / b; return a % b != 0 && (a < 0) != (b < 0) ? q - 1 : q; }
Int floor_mod(Int a, Int b) { const Int r = a % b; return r != 0 && (r < 0) != (b < 0) ? r + b : r; }
Int power(Int base, Int n) {
    Int out = 1;
    for (;; base = multiply(base, base)) {
        if (n & 1) out = multiply(out, base);
        if (!(n >>= 1)) return out;
    }
}
Int ten(int n) { return power(10, n); }

Decimal at_places(Decimal d, int places) { return {multiply(d.digits, ten(places - d.places)), places}; }
Int half_even(Int n, Int by) {  // n / by, by > 0
    const Int q = floor_div(n, by), twice = (n - q * by) * 2;
    return twice > by || (twice == by && (q & 1)) ? q + 1 : q;
}
Decimal at_precision(Decimal d, int places) { return places >= d.places ? at_places(d, places) : Decimal{half_even(d.digits, ten(d.places - places)), places}; }
int digits_of(Int n) { int c = 1; for (; n /= 10; ++c) {} return c; }

Decimal divide(const Decimal& a, const Decimal& b) {  // to 28 digits, like Python's default context
    const int shift = std::max(0, digits_of(b.digits) - digits_of(a.digits) + 29);
    const Int num = multiply(a.digits, ten(shift));
    Int q = num / b.digits;
    int places = a.places - b.places + shift;
    if (num % b.digits != 0) { if (q % 5 == 0) q += q < 0 ? -1 : 1; }
    else for (; places > a.places - b.places && q % 10 == 0; --places) q /= 10;
    for (; digits_of(q) > 28 && places > 0; --places) q = half_even(q, 10);
    for (; places < 0; ++places) q = multiply(q, 10);
    return {q, places};
}

struct Trash {  // so that letting go of deeply nested values does not use up the stack
    std::vector<Values> pending;
    bool busy = false;
};
void drop(Values v) {
    thread_local Trash trash;
    if (v.empty()) return;
    trash.pending.push_back(std::move(v));
    if (trash.busy) return;
    trash.busy = true;
    while (!trash.pending.empty()) {
        Values one = std::move(trash.pending.back());
        trash.pending.pop_back();
        one.clear();
    }
    trash.busy = false;
}
}  // namespace

void step(std::int64_t n) {
    if (!budget) return;
    if ((budget->steps -= n) < 0) fail("TemplateRuntimeError", "This template takes too many steps.");
    if ((budget->steps & 1023) < n && std::chrono::steady_clock::now() > budget->until) fail("TemplateRuntimeError", "This template takes too long.");
}
void spend(size_t bytes) {
    if (bytes > largest) fail("MemoryError", "This value would be too large.");
    if (budget && (budget->bytes -= std::int64_t(bytes)) < 0) fail("MemoryError", "This template uses too much memory.");
}
Deeper::Deeper() {
    if (budget && ++budget->depth > 1500) --budget->depth, fail("RecursionError", "maximum recursion depth exceeded");
}
Deeper::~Deeper() { if (budget) --budget->depth; }

Value::Value(std::string s, bool safe) {
    if (s.size() > 256) spend(s.size());
    v = Text{std::make_shared<const std::string>(std::move(s)), safe};
}
double Value::as_double() const {
    if (floating()) return std::get<3>(v);
    if (decimal()) return std::strtod(decimal_text(std::get<4>(v)).c_str(), nullptr);
    return double(as_int());
}

Seq::Seq(Kind k, Values items) : kind(k), v(std::move(items)) { spend(v.size() * sizeof(Value)); }
Seq::~Seq() { drop(std::move(v)); }
Dict::~Dict() {
    Values all;
    for (auto& [k, x] : items) all.push_back(std::move(x));
    drop(std::move(all));
}
Value* Dict::find(const Value& k) {
    const auto it = index_.find(key(k));
    return it == index_.end() ? nullptr : &items[it->second].second;
}
void Dict::set(const Value& k, Value x) {
    const auto [it, fresh] = index_.emplace(key(k), items.size());
    if (!fresh) { items[it->second].second = std::move(x); return; }
    spend(2 * sizeof(Value));
    items.emplace_back(k, std::move(x));
}
bool Dict::erase(const Value& k) {
    const auto it = index_.find(key(k));
    if (it == index_.end()) return false;
    const size_t at = it->second;
    step(std::int64_t(items.size() / 16));
    items.erase(items.begin() + long(at));
    index_.erase(it);
    for (auto& [name, n] : index_) n -= n > at;
    return true;
}

std::string Missing::message() const {
    if (!hint.empty()) return hint;
    if (owner.empty()) return quote_text(name) + " is undefined";
    return element ? owner + " has no element " + name : "'" + owner + "' has no attribute " + quote_text(name);
}
void Missing::fail() const { throw Error(error, message(), 0, true); }

Bound bind(Args& a, const std::string& f, const std::vector<const char*>& names, size_t required) {
    Bound out;
    out.v.resize(names.size());
    if (a.list.size() > names.size()) fail("TypeError", std::format("{}() takes {} positional argument{} but {} {} given", f, required == names.size() ? std::to_string(required) : std::format("from {} to {}", required, names.size()),
                                                                    names.size() == 1 ? "" : "s", a.list.size(), a.list.size() == 1 ? "was" : "were"));
    for (size_t i = 0; i < a.list.size(); ++i) out.v[i] = a.list[i];
    for (auto& [name, x] : a.named) {
        const auto at = std::ranges::find(names, string_view(name), [](const char* n) { return string_view(n); });
        if (at == names.end()) fail("TypeError", std::format("{}() got an unexpected keyword argument '{}'", f, name));
        auto& slot = out.v[size_t(at - names.begin())];
        if (slot) fail("TypeError", std::format("{}() got multiple values for argument '{}'", f, name));
        slot = x;
    }
    std::vector<std::string> lacking;
    for (size_t i = 0; i < required; ++i)
        if (!out.v[i]) lacking.push_back("'" + std::string(names[i]) + "'");
    if (!lacking.empty()) {
        std::string all;
        for (size_t i = 0; i < lacking.size(); ++i) all += (i == 0 ? "" : i + 1 < lacking.size() ? ", " : lacking.size() == 2 ? " and " : ", and ") + lacking[i];
        fail("TypeError", std::format("{}() missing {} required positional argument{}: {}", f, lacking.size(), lacking.size() == 1 ? "" : "s", all));
    }
    return out;
}

std::string Object::repr() { return "<" + type() + " object>"; }
std::string Object::key() { return std::format("@{}", static_cast<const void*>(this)); }
std::string Object::format(const std::string& spec) {
    if (!spec.empty()) fail("TypeError", std::format("unsupported format string passed to {}.__format__", type().substr(type().rfind('.') + 1)));
    return str();
}
std::string Function::repr() { return owner.empty() ? "<function " + name + ">" : "<built-in method " + name + " of " + owner + " object>"; }

Value function(std::string name, Call f, std::string owner) { return Value(std::make_shared<Function>(std::move(name), std::move(f), std::move(owner))); }
Value list(Values v) { return Value(std::make_shared<Seq>(Seq::List, std::move(v))); }
Value tuple(Values v) { return Value(std::make_shared<Seq>(Seq::Tuple, std::move(v))); }
Value generator(Values v, const std::string& name) {
    auto s = std::make_shared<Seq>(Seq::Generator, std::move(v));
    s->text = "<" + name + ">";
    return Value(std::move(s));
}
Value dict(std::vector<std::pair<Value, Value>> items) {
    auto d = std::make_shared<Dict>();
    for (auto& [k, x] : items) d->set(k, std::move(x));
    return Value(std::move(d));
}
Value from_json(const Json& j) {
    switch (j.type()) {
        case Json::value_t::boolean: return j.get<bool>();
        case Json::value_t::number_integer: return j.get<std::int64_t>();
        case Json::value_t::number_unsigned: return Int(j.get<std::uint64_t>());
        case Json::value_t::number_float: return j.get<double>();
        case Json::value_t::string: return j.get<std::string>();
        case Json::value_t::array: {
            Values v;
            for (const Json& x : j) v.push_back(from_json(x));
            return list(std::move(v));
        }
        case Json::value_t::object: {
            auto d = std::make_shared<Dict>();
            for (const auto& [k, x] : j.items()) d->set(k, from_json(x));
            return Value(std::move(d));
        }
        default: return {};
    }
}

// --- names and printing ---

std::string class_name(const Value& v) {
    if (v.none()) return "NoneType";
    if (v.boolean()) return "bool";
    if (v.integer()) return "int";
    if (v.floating()) return "float";
    if (v.decimal()) return "decimal.Decimal";
    if (v.text()) return v.safe() ? "markupsafe.Markup" : "str";
    if (const Seq* s = v.seq()) {
        static const char* const names[]{"list", "tuple", "dict_keys", "dict_items", "dict_values", "range", "generator"};
        return s->names.empty() ? names[s->kind] : "jinja2.filters._GroupTuple";
    }
    if (v.dict()) return "dict";
    if (v.missing()) return "jinja2.runtime.Undefined";
    return v.object()->type();
}
std::string short_name(const Value& v) {
    const std::string n = class_name(v);
    return n.substr(n.rfind('.') + 1);
}
std::string type_text(const Value& v) { return v.none() ? "None" : v.missing() ? "Undefined" : class_name(v) + " object"; }

std::string int_text(Int n) {
    if (n == 0) return "0";
    std::string out;
    const bool minus = n < 0;
    for (unsigned __int128 u = minus ? -static_cast<unsigned __int128>(n) : static_cast<unsigned __int128>(n); u; u /= 10) out += char('0' + int(u % 10));
    if (minus) out += '-';
    std::ranges::reverse(out);
    return out;
}
std::string decimal_text(const Decimal& d) {
    std::string s = int_text(d.digits < 0 ? -d.digits : d.digits);
    if (d.places > 0) {
        if (int(s.size()) <= d.places) s.insert(0, size_t(d.places) + 1 - s.size(), '0');
        s.insert(s.size() - size_t(d.places), 1, '.');
    }
    return d.digits < 0 ? "-" + s : s;
}
std::string float_text(double d) {
    if (std::isnan(d)) return "nan";
    if (std::isinf(d)) return d < 0 ? "-inf" : "inf";
    char buffer[40];
    const auto end = std::to_chars(buffer, buffer + sizeof buffer, d, std::chars_format::scientific).ptr;  // the shortest that reads back the same
    std::string s(buffer, end);
    const auto e = s.find('e');
    const int exponent = std::stoi(s.substr(e + 1));
    std::string digits = s.substr(0, e), sign;
    if (digits[0] == '-') sign = "-", digits.erase(0, 1);
    std::erase(digits, '.');
    if (exponent < -4 || exponent >= 16) return sign + digits.substr(0, 1) + (digits.size() > 1 ? "." + digits.substr(1) : "") + std::format("e{}{:02}", exponent < 0 ? '-' : '+', std::abs(exponent));
    if (exponent < 0) return sign + "0." + std::string(size_t(-exponent - 1), '0') + digits;
    if (int(digits.size()) <= exponent + 1) return sign + digits + std::string(size_t(exponent + 1) - digits.size(), '0') + ".0";
    return sign + digits.substr(0, size_t(exponent) + 1) + "." + digits.substr(size_t(exponent) + 1);
}
std::string quote_text(const std::string& s) {
    const char q = s.contains('\'') && !s.contains('"') ? '"' : '\'';
    std::string out(1, q);
    const auto put = [&](char32_t c) {
        if (c == U'\\' || c == char32_t(q)) out += '\\', out += char(c);
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else if (c < 32 || (c >= 0x7F && c <= 0xA0) || c == 0xAD) out += std::format("\\x{:02x}", unsigned(c));
        else if ((c >= 0x2000 && c <= 0x200F) || (c >= 0x2028 && c <= 0x202F) || (c >= 0x205F && c <= 0x206F) || c == 0x3000 || c == 0xFEFF || (c >= 0xD800 && c <= 0xF8FF)) out += std::format("\\u{:04x}", unsigned(c));
        else out += c < 0x80 ? std::string(1, char(c)) : encode(std::u32string(1, c));
    };
    if (is_ascii(s)) for (char c : s) put(char32_t(static_cast<unsigned char>(c)));
    else for (char32_t c : decode(s)) put(c);
    return out + q;
}

std::string repr(const Value& v) {
    if (v.none()) return "None";
    if (v.boolean()) return v.as_int() ? "True" : "False";
    if (v.integer()) return int_text(v.as_int());
    if (v.floating()) return float_text(v.as_double());
    if (v.decimal()) return "Decimal('" + decimal_text(v.as_decimal()) + "')";
    if (v.text()) return v.safe() ? "Markup(" + quote_text(v.as_text()) + ")" : quote_text(v.as_text());
    if (const Missing* m = v.missing()) { if (m->kind == Missing::Strict) m->fail(); return "Undefined"; }
    const Deeper guard;
    step();
    std::string out;
    if (const Seq* s = v.seq()) {
        if (!s->text.empty()) return s->text;
        for (const Value& x : s->v) {
            out += (out.empty() ? "" : ", ") + repr(x);
            if (out.size() > largest) spend(out.size());
        }
        if (s->kind == Seq::Tuple) return "(" + out + (s->v.size() == 1 ? ",)" : ")");
        const std::string name = class_name(v);
        return s->kind == Seq::List ? "[" + out + "]" : name + "([" + out + "])";
    }
    if (const Dict* d = v.dict()) {
        for (const auto& [k, x] : d->items) {
            out += (out.empty() ? "" : ", ") + repr(k) + ": " + repr(x);
            if (out.size() > largest) spend(out.size());
        }
        return "{" + out + "}";
    }
    return v.object()->repr();
}
std::string str(const Value& v) {
    if (v.text()) return v.as_text();
    if (v.decimal()) return decimal_text(v.as_decimal());
    if (Object* o = v.object()) return o->str();
    if (const Missing* m = v.missing()) {
        if (m->kind == Missing::Strict) m->fail();
        if (m->kind != Missing::Debug) return "";
        return "{{ " + (!m->hint.empty() ? "undefined value printed: " + m->hint : m->owner.empty() ? m->name : "no such element: " + m->shown_owner + "[" + (m->element ? m->name : quote_text(m->name)) + "]") + " }}";
    }
    return repr(v);
}

// --- truth, order, equality ---

bool truth(const Value& v) {
    if (v.none()) return false;
    if (v.integer()) return v.as_int() != 0;
    if (v.floating()) return v.as_double() != 0;
    if (v.decimal()) return v.as_decimal().digits != 0;
    if (v.text()) return !v.as_text().empty();
    if (const Seq* s = v.seq()) return s->kind == Seq::Generator || !s->v.empty();
    if (const Dict* d = v.dict()) return !d->items.empty();
    if (const Missing* m = v.missing()) { if (m->kind == Missing::Strict) m->fail(); return false; }
    return v.object()->truth();
}

namespace {
int numbers(const Value& a, const Value& b) {
    if (a.integer() && b.integer()) return a.as_int() < b.as_int() ? -1 : a.as_int() > b.as_int();
    if (!a.floating() && !b.floating()) {
        const Decimal x = a.as_decimal(), y = b.as_decimal();
        const int places = std::max(x.places, y.places);
        const Int p = at_places(x, places).digits, q = at_places(y, places).digits;
        return p < q ? -1 : p > q;
    }
    const double x = a.as_double(), y = b.as_double();
    return x < y ? -1 : x > y ? 1 : x == y ? 0 : 2;
}
bool same_kind(const Seq& a, const Seq& b) { return a.kind == b.kind && a.kind != Seq::Generator; }
}  // namespace

bool equal(const Value& a, const Value& b) {
    if (a.number() && b.number()) return numbers(a, b) == 0;
    if (a.text() && b.text()) return a.as_text() == b.as_text();
    if (a.none() || b.none()) return a.none() && b.none();
    if (const Missing *x = a.missing(), *y = b.missing(); x || y) {
        for (const Missing* m : {x, y}) if (m && m->kind == Missing::Strict) m->fail();
        return x && y;
    }
    if (Object* x = a.object()) return x->equals(b);
    if (Object* y = b.object()) return y->equals(a);
    const Deeper guard;
    step();
    if (const Seq *x = a.seq(), *y = b.seq(); x && y) return x == y || (same_kind(*x, *y) && std::ranges::equal(x->v, y->v, equal));
    if (Dict *x = a.dict(), *y = b.dict(); x && y) {
        if (x->items.size() != y->items.size()) return false;
        for (const auto& [k, one] : x->items)
            if (const Value* other = y->find(k); !other || !equal(one, *other)) return false;
        return true;
    }
    return false;
}

int compare(const Value& a, const Value& b, const char* op) {
    if (a.number() && b.number()) return numbers(a, b);
    if (a.text() && b.text()) return a.as_text().compare(b.as_text()) < 0 ? -1 : a.as_text() != b.as_text();  // the order of UTF-8 is that of characters
    for (const Value* x : {&a, &b}) if (const Missing* m = x->missing()) m->fail();
    if (const Seq *x = a.seq(), *y = b.seq(); x && y && same_kind(*x, *y) && (x->kind == Seq::List || x->kind == Seq::Tuple)) {
        const Deeper guard;
        for (size_t i = 0; i < std::min(x->v.size(), y->v.size()); ++i) {
            step();
            if (!equal(x->v[i], y->v[i])) return compare(x->v[i], y->v[i], op);
        }
        return x->v.size() < y->v.size() ? -1 : x->v.size() > y->v.size();
    }
    if (Object* x = a.object()) if (const auto r = x->compare(b)) return *r;
    if (Object* y = b.object()) if (const auto r = y->compare(a)) return -*r;
    fail("TypeError", std::format("'{}' not supported between instances of '{}' and '{}'", op, short_name(a), short_name(b)));
}
bool less(const Value& a, const Value& b) { step(); return compare(a, b) == -1; }

std::string key(const Value& v) {
    if (v.text()) return "s" + v.as_text();
    if (v.none()) return "N";
    if (v.integer()) return "n" + int_text(v.as_int());
    if (v.floating()) {
        const double d = v.as_double();
        return std::trunc(d) == d && std::abs(d) < 1e18 ? "n" + std::to_string(std::int64_t(d)) : "f" + float_text(d);
    }
    if (v.decimal()) {
        Decimal d = v.as_decimal();
        while (d.places > 0 && d.digits % 10 == 0) d.digits /= 10, --d.places;
        return d.places ? "f" + decimal_text(d) : "n" + int_text(d.digits);
    }
    if (const Missing* m = v.missing()) { if (m->kind == Missing::Strict) m->fail(); return "U"; }
    if (Object* o = v.object()) return "o" + o->key();
    const Deeper guard;
    if (const Seq* s = v.seq(); s && s->kind == Seq::Tuple) {
        std::string out = "(";
        for (const Value& x : s->v) {
            const std::string k = key(x);
            out += std::to_string(k.size()) + ":" + k;
        }
        spend(out.size());
        return out;
    }
    fail("TypeError", "unhashable type: '" + short_name(v) + "'");
}

// --- collections ---

Values iterate(const Value& v) {
    if (Seq* s = v.seq()) {
        step(std::int64_t(s->v.size() / 8));
        if (s->kind != Seq::Generator) return s->v;
        Values rest(s->v.begin() + long(std::min(s->at, s->v.size())), s->v.end());
        s->at = s->v.size();
        return rest;
    }
    if (const Dict* d = v.dict()) {
        Values keys;
        for (const auto& [k, x] : d->items) keys.push_back(k);
        return keys;
    }
    if (v.text()) {
        Values out;
        spend(v.as_text().size() * sizeof(Value));
        for (char32_t c : decode(v.as_text())) out.emplace_back(encode(std::u32string(1, c)), v.safe());
        return out;
    }
    if (const Missing* m = v.missing()) { if (m->kind == Missing::Strict) m->fail(); return {}; }
    if (Object* o = v.object())
        if (auto all = o->iterate()) return std::move(*all);
    fail("TypeError", "'" + short_name(v) + "' object is not iterable");
}
size_t length(const Value& v) {
    if (v.text()) return characters(v.as_text());
    if (const Seq* s = v.seq(); s && s->kind != Seq::Generator) return s->v.size();
    if (const Dict* d = v.dict()) return d->items.size();
    if (const Missing* m = v.missing()) { if (m->kind == Missing::Strict) m->fail(); return 0; }
    if (Object* o = v.object())
        if (const auto n = o->length()) return *n;
    fail("TypeError", "object of type '" + short_name(v) + "' has no len()");
}
bool contains(const Value& where, const Value& what) {
    if (where.text()) {
        if (const Missing* m = what.missing()) m->fail();
        if (!what.text()) fail("TypeError", "'in <string>' requires string as left operand, not " + short_name(what));
        return where.as_text().contains(what.as_text());
    }
    if (Dict* d = where.dict()) return d->find(what);
    if (Object* o = where.object())
        if (const auto in = o->contains(what)) return *in;
    if (!where.seq() && !where.missing() && !where.object()) fail("TypeError", "argument of type '" + short_name(where) + "' is not a container or iterable");
    for (const Value& x : iterate(where)) {
        step();
        if (equal(x, what)) return true;
    }
    return false;
}

std::optional<Value> item(const Value& v, const Value& index) {
    if (Dict* d = v.dict()) {
        if (index.seq() && index.seq()->kind != Seq::Tuple) return {};
        const Value* x = index.dict() ? nullptr : d->find(index);
        return x ? std::optional(*x) : std::nullopt;
    }
    if (Object* o = v.object()) return o->item(index);
    if (const Missing* m = v.missing()) m->fail();
    if (!index.integer()) return {};
    Int i = index.as_int();
    if (const Seq* s = v.seq()) {
        if (s->kind != Seq::List && s->kind != Seq::Tuple && s->kind != Seq::Range) return {};
        if (i < 0) i += Int(s->v.size());
        return i < 0 || i >= Int(s->v.size()) ? std::nullopt : std::optional(s->v[size_t(i)]);
    }
    if (!v.text()) return {};
    const std::string& s = v.as_text();
    if (is_ascii(s)) {
        if (i < 0) i += Int(s.size());
        return i < 0 || i >= Int(s.size()) ? std::nullopt : std::optional(Value(std::string(1, s[size_t(i)]), v.safe()));
    }
    const std::u32string all = decode(s);
    if (i < 0) i += Int(all.size());
    return i < 0 || i >= Int(all.size()) ? std::nullopt : std::optional(Value(encode(std::u32string(1, all[size_t(i)])), v.safe()));
}

Value slice(const Value& v, const Value& from, const Value& to, const Value& by) {
    if (Object* o = v.object()) {
        if (auto part = o->item(tuple({"slice", from, to, by}))) return *part;
        fail("TypeError", "'" + short_name(v) + "' object is not subscriptable");
    }
    const Seq* s = v.seq();
    if (!v.text() && (!s || (s->kind != Seq::List && s->kind != Seq::Tuple && s->kind != Seq::Range))) fail("TypeError", "'" + short_name(v) + "' object is not subscriptable");
    for (const Value* x : {&from, &to, &by})
        if (!x->none() && !x->integer()) fail("TypeError", "slice indices must be integers or None or have an __index__ method");
    const std::u32string text = v.text() ? decode(v.as_text()) : std::u32string();
    const Int n = Int(v.text() ? text.size() : s->v.size()), pace = by.none() ? Int(1) : by.as_int();
    if (pace == 0) fail("ValueError", "slice step cannot be zero");
    const auto place = [&](const Value& x, Int otherwise) {
        if (x.none()) return otherwise;
        Int i = x.as_int();
        if (i < 0) i += n;
        return pace > 0 ? std::clamp<Int>(i, 0, n) : std::clamp<Int>(i, -1, n - 1);
    };
    const Int start = place(from, pace > 0 ? 0 : n - 1), end = place(to, pace > 0 ? n : -1);
    std::u32string cut;
    Values some;
    for (Int i = start; pace > 0 ? i < end : i > end; i += pace) {
        if (v.text()) cut += text[size_t(i)];
        else some.push_back(s->v[size_t(i)]);
    }
    step(std::int64_t(some.size() + cut.size()) / 8);
    if (v.text()) return Value(encode(cut), v.safe());
    return s->kind == Seq::Tuple ? tuple(std::move(some)) : list(std::move(some));
}

// --- arithmetic ---

namespace {
Value repeated(const Value& v, Int n) {
    if (n < 0) n = 0;
    const size_t size = v.text() ? v.as_text().size() : v.seq()->v.size() * sizeof(Value);
    if (size && n > Int(largest / size)) spend(largest + 1);
    if (v.text()) {
        std::string out;
        out.reserve(size * size_t(n));
        for (Int i = 0; i < n; ++i) out += v.as_text();
        return Value(std::move(out), v.safe());
    }
    Values out;
    for (Int i = 0; i < n; ++i) out.insert(out.end(), v.seq()->v.begin(), v.seq()->v.end());
    return v.seq()->kind == Seq::Tuple ? tuple(std::move(out)) : list(std::move(out));
}
[[noreturn]] void by_zero(const char* text = "division by zero") { fail("ZeroDivisionError", text); }

Value decimals(string_view op, const Decimal& a, const Decimal& b) {
    const int places = std::max(a.places, b.places);
    if (op == "+" || op == "-") {
        const Int x = at_places(a, places).digits, y = at_places(b, places).digits;
        return Decimal{op == "+" ? add(x, y) : subtract(x, y), places};
    }
    if (op == "*") return Decimal{multiply(a.digits, b.digits), a.places + b.places};
    if (op == "**") {
        if (b.places == 0 && b.digits >= 0 && b.digits < 100) return Decimal{power(a.digits, b.digits), a.places * int(b.digits)};
        return std::pow(Value(a).as_double(), Value(b).as_double());
    }
    if (b.digits == 0) fail("decimal.DivisionByZero", "[<class 'decimal.DivisionByZero'>]");
    if (op == "/") return divide(a, b);
    const Int x = at_places(a, places).digits, y = at_places(b, places).digits;
    if (op == "//") return Decimal{x / y, 0};
    return Decimal{x % y, places};
}
}  // namespace

Value binary(string_view op, const Value& a, const Value& b) {
    step();
    for (const Value* x : {&a, &b}) if (const Missing* m = x->missing()) m->fail();
    if (a.integer() && b.integer()) {
        const Int x = a.as_int(), y = b.as_int();
        if (op == "+") return add(x, y);
        if (op == "-") return subtract(x, y);
        if (op == "*") return multiply(x, y);
        if (op == "**") return y < 0 ? (x == 0 ? (by_zero("zero to a negative power"), Value()) : Value(std::pow(double(x), double(y)))) : Value(x == 0 || x == 1 ? (y == 0 ? Int(1) : x) : x == -1 ? (y % 2 ? Int(-1) : Int(1)) : y > 127 ? (too_large(), Int(0)) : power(x, y));
        if (y == 0) by_zero();
        if (op == "/") return double(x) / double(y);
        return op == "//" ? floor_div(x, y) : floor_mod(x, y);
    }
    if (a.number() && b.number()) {
        if ((a.decimal() && b.floating()) || (a.floating() && b.decimal())) bad_operands(op, a, b);
        if (a.decimal() || b.decimal()) return decimals(op, a.as_decimal(), b.as_decimal());
        const double x = a.as_double(), y = b.as_double();
        if (op == "+") return x + y;
        if (op == "-") return x - y;
        if (op == "*") return x * y;
        if (op == "**") {
            if (x == 0 && y < 0) by_zero("zero to a negative power");
            const double r = std::pow(x, y);
            if (std::isinf(r) && !std::isinf(x) && !std::isinf(y)) fail("OverflowError", "(34, 'Numerical result out of range')");
            if (std::isnan(r) && !std::isnan(x) && !std::isnan(y)) fail("ValueError", "complex numbers are not supported");
            return r;
        }
        if (y == 0) by_zero();
        if (op == "/") return x / y;
        double rest = std::fmod(x, y);
        if (rest != 0 && (rest < 0) != (y < 0)) rest += y;
        if (op == "%") return rest == 0 ? std::copysign(0.0, y) : rest;
        const double q = (x - rest) / y;
        return std::floor(q + (q - std::floor(q) > 0.5 ? 1 : 0));
    }
    if (op == "+") {
        if (a.text() && b.text()) return add_text(a, b);
        const Seq *x = a.seq(), *y = b.seq();
        if (x && y && x->kind == y->kind && (x->kind == Seq::List || x->kind == Seq::Tuple)) {
            Values all = x->v;
            all.insert(all.end(), y->v.begin(), y->v.end());
            return x->kind == Seq::Tuple ? tuple(std::move(all)) : list(std::move(all));
        }
        if (a.text() && !b.object()) fail("TypeError", "can only concatenate str (not \"" + short_name(b) + "\") to str");
        if (x && x->kind <= Seq::Tuple && !b.object()) fail("TypeError", std::format("can only concatenate {0} (not \"{1}\") to {0}", short_name(a), short_name(b)));
    }
    if (op == "*") {
        const auto repeats = [](const Value& v) { return v.text() || (v.seq() && v.seq()->kind <= Seq::Tuple); };
        if (repeats(a) && b.integer()) return repeated(a, b.as_int());
        if (repeats(b) && a.integer()) return repeated(b, a.as_int());
        if ((repeats(a) && !b.object()) || (repeats(b) && !a.object())) fail("TypeError", "can't multiply sequence by non-int of type '" + short_name(repeats(a) ? b : a) + "'");
    }
    if (op == "%" && a.text()) return percent(a, b);
    if (Object* o = a.object()) if (auto r = o->operate(op, b, false)) return *r;
    if (Object* o = b.object()) if (auto r = o->operate(op, a, true)) return *r;
    if (op == "+" && a.text()) fail("TypeError", "can only concatenate str (not \"" + short_name(b) + "\") to str");
    bad_operands(op, a, b);
}
Value negative(const Value& v) {
    if (const Missing* m = v.missing()) m->fail();
    if (v.integer()) return subtract(0, v.as_int());
    if (v.floating()) return -v.as_double();
    if (v.decimal()) return Decimal{-v.as_decimal().digits, v.as_decimal().places};
    fail("TypeError", "bad operand type for unary -: '" + short_name(v) + "'");
}

Int to_int(const Value& v, int base, bool given) {
    if (v.text()) {
        std::string s = strip(v.as_text());
        const std::string shown = "invalid literal for int() with base " + std::to_string(base) + ": " + quote_text(v.as_text());
        bool minus = false;
        size_t i = 0;
        if (i < s.size() && (s[i] == '+' || s[i] == '-')) minus = s[i++] == '-';
        if (i + 1 < s.size() && s[i] == '0') {
            const char c = char(std::tolower(s[i + 1]));
            const int by = c == 'x' ? 16 : c == 'o' ? 8 : c == 'b' ? 2 : 0;
            if (by && (base == by || base == 0)) base = by, i += 2 + (i + 2 < s.size() && s[i + 2] == '_');
        }
        if (base == 0) base = 10;
        if (i >= s.size()) fail("ValueError", shown);
        Int n = 0;
        for (bool digit = false; i < s.size(); ++i) {
            const char c = s[i];
            if (c == '_' && digit && i + 1 < s.size()) { digit = false; continue; }
            const int d = c >= '0' && c <= '9' ? c - '0' : std::isalpha(static_cast<unsigned char>(c)) ? std::tolower(c) - 'a' + 10 : 99;
            if (d >= base) fail("ValueError", shown);
            n = add(multiply(n, base), d), digit = true;
        }
        return minus ? -n : n;
    }
    if (given) fail("TypeError", "int() can't convert non-string with explicit base");
    if (v.integer()) return v.as_int();
    if (v.floating()) {
        const double d = v.as_double();
        if (std::isnan(d)) fail("ValueError", "cannot convert float NaN to integer");
        if (std::isinf(d)) fail("OverflowError", "cannot convert float infinity to integer");
        if (std::abs(d) > 1e38) too_large();
        return Int(d);
    }
    if (v.decimal()) return v.as_decimal().digits / ten(v.as_decimal().places);
    if (const Missing* m = v.missing()) m->fail();
    if (Object* o = v.object())
        if (const auto n = o->whole()) return *n;
    fail("TypeError", "int() argument must be a string, a bytes-like object or a real number, not '" + short_name(v) + "'");
}
double to_float(const Value& v) {
    if (v.number()) return v.as_double();
    if (const Missing* m = v.missing()) m->fail();
    if (!v.text()) fail("TypeError", "float() argument must be a string or a real number, not '" + short_name(v) + "'");
    std::string s = strip(v.as_text()), plain;
    for (size_t i = 0; i < s.size(); ++i)
        if (s[i] != '_' || i == 0 || i + 1 == s.size() || !std::isdigit(static_cast<unsigned char>(s[i - 1])) || !std::isdigit(static_cast<unsigned char>(s[i + 1]))) plain += char(std::tolower(s[i]));
    std::string bare = plain.starts_with('-') || plain.starts_with('+') ? plain.substr(1) : plain;
    char* end = nullptr;
    const double d = std::strtod(plain.c_str(), &end);
    const bool word = bare == "nan" || bare == "inf" || bare == "infinity";
    if (plain.empty() || *end || (!word && bare.find_first_not_of("0123456789.e+-") != std::string::npos)) fail("ValueError", "could not convert string to float: " + quote_text(v.as_text()));
    return d;
}
Value rounded(const Value& v, int places, bool given) {
    if (const Missing* m = v.missing()) m->fail();
    if (v.integer()) {
        if (places >= 0) return v.as_int();
        if (places < -38) return 0;
        const Int by = ten(-places);
        return multiply(half_even(v.as_int(), by), by);
    }
    if (v.decimal()) {
        const Decimal d = at_precision(v.as_decimal(), std::max(places, 0));
        return given ? Value(d) : Value(d.digits);
    }
    if (!v.floating()) fail("TypeError", "type " + short_name(v) + " doesn't define __round__ method");
    const double d = v.as_double();
    if (!given) return to_int(Value(std::nearbyint(d)));
    if (!std::isfinite(d) || places > 330) return d;
    if (places < 0) {
        const double by = std::pow(10.0, -places);
        return std::nearbyint(d / by) * by;
    }
    return std::strtod(std::format("{:.{}f}", d, places).c_str(), nullptr);
}

// --- HTML ---

std::string escaped(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c == '&') out += "&amp;";
        else if (c == '<') out += "&lt;";
        else if (c == '>') out += "&gt;";
        else if (c == '\'') out += "&#39;";
        else if (c == '"') out += "&#34;";
        else out += c;
    }
    return out;
}
std::string escape(const Value& v) { return v.safe() ? v.as_text() : escaped(str(v)); }
Value add_text(const Value& a, const Value& b) {
    if (a.safe() || b.safe()) return Value(escape(a) + escape(b), true);
    return Value(str(a) + str(b));
}
Value join(const Value& between, const Values& parts) {
    std::string out;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (const Missing* m = parts[i].missing()) m->fail();
        if (!parts[i].text() && !between.safe()) fail("TypeError", std::format("sequence item {}: expected str instance, {} found", i, short_name(parts[i])));
        if (i) out += between.as_text();
        out += between.safe() ? escape(parts[i]) : parts[i].as_text();
        if (out.size() > largest) spend(out.size());
    }
    step(std::int64_t(parts.size()));
    return Value(std::move(out), between.safe());
}

// --- JSON and pprint ---

namespace {
void json_text(std::string& out, const std::string& s) { out += Json(s).dump(-1, ' ', true, Json::error_handler_t::replace); }

void write_json(std::string& out, const Value& v, int indent, int depth) {
    const Deeper guard;
    step();
    if (out.size() > largest) spend(out.size());
    if (v.none()) out += "null";
    else if (v.boolean()) out += v.as_int() ? "true" : "false";
    else if (v.integer()) out += int_text(v.as_int());
    else if (v.floating()) {
        const double d = v.as_double();
        out += std::isnan(d) ? "NaN" : std::isinf(d) ? (d < 0 ? "-Infinity" : "Infinity") : float_text(d);
    } else if (v.text()) json_text(out, v.as_text());
    else if (const Seq* s = v.seq(); s && s->kind <= Seq::Tuple) {
        if (s->v.empty()) { out += "[]"; return; }
        out += '[';
        for (size_t i = 0; i < s->v.size(); ++i) {
            if (i) out += indent < 0 ? ", " : ",";
            if (indent >= 0) out += "\n" + std::string(size_t(indent) * size_t(depth + 1), ' ');
            write_json(out, s->v[i], indent, depth + 1);
        }
        if (indent >= 0) out += "\n" + std::string(size_t(indent) * size_t(depth), ' ');
        out += ']';
    } else if (const Dict* d = v.dict()) {
        if (d->items.empty()) { out += "{}"; return; }
        std::vector<const std::pair<Value, Value>*> all;
        for (const auto& x : d->items) all.push_back(&x);
        std::ranges::stable_sort(all, [](const auto* a, const auto* b) { return less(a->first, b->first); });
        out += '{';
        for (bool first = true; const auto* x : all) {
            if (!first) out += indent < 0 ? ", " : ",";
            first = false;
            if (indent >= 0) out += "\n" + std::string(size_t(indent) * size_t(depth + 1), ' ');
            const Value& k = x->first;
            if (k.text()) json_text(out, k.as_text());
            else if (k.none() || k.number()) { out += '"'; write_json(out, k, -1, 0); out += '"'; }
            else fail("TypeError", "keys must be str, int, float, bool or None, not " + short_name(k));
            out += ": ";
            write_json(out, x->second, indent, depth + 1);
        }
        if (indent >= 0) out += "\n" + std::string(size_t(indent) * size_t(depth), ' ');
        out += '}';
    } else fail("TypeError", "Object of type " + short_name(v) + " is not JSON serializable");
}

struct Pretty {
    std::string out;
    static std::vector<std::pair<Value, Value>> sorted(const Dict& d) {
        auto all = d.items;
        std::ranges::stable_sort(all, [](const auto& a, const auto& b) { try { return less(a.first, b.first); } catch (const Error&) { return class_name(a.first) < class_name(b.first); } });
        return all;
    }
    static std::string plain(const Value& v) {
        const Deeper guard;
        std::string s;
        if (const Dict* d = v.dict()) {
            for (const auto& [k, x] : sorted(*d)) s += (s.empty() ? "" : ", ") + plain(k) + ": " + plain(x);
            return "{" + s + "}";
        }
        if (const Seq* q = v.seq(); q && q->kind <= Seq::Tuple) {
            for (const Value& x : q->v) s += (s.empty() ? "" : ", ") + plain(x);
            return q->kind == Seq::List ? "[" + s + "]" : "(" + s + (q->v.size() == 1 ? ",)" : ")");
        }
        return repr(v);
    }
    void text(const Value& v, int indent, int allowance, int level) {  // long text goes over several lines, broken after spaces
        std::vector<std::string> chunks;
        const auto all = lines(v.as_text(), true);
        if (level == 1) ++indent, ++allowance;
        const int most = 80 - indent;
        std::string last;
        for (size_t i = 0; i < all.size(); ++i) {
            last = quote_text(all[i]);
            const int here = i + 1 == all.size() ? most - allowance : most;
            if (int(characters(last)) <= here) { chunks.push_back(last); continue; }
            std::vector<std::string> parts;
            for (size_t at = 0; at < all[i].size();) {
                size_t end = at;
                while (end < all[i].size() && !std::isspace(static_cast<unsigned char>(all[i][end]))) ++end;
                while (end < all[i].size() && std::isspace(static_cast<unsigned char>(all[i][end]))) ++end;
                parts.push_back(all[i].substr(at, end - at)), at = end;
            }
            std::string current;
            for (size_t j = 0; j < parts.size(); ++j) {
                const std::string candidate = current + parts[j];
                const int room = j + 1 == parts.size() && i + 1 == all.size() ? most - allowance : most;
                if (int(characters(quote_text(candidate))) > room) {
                    if (!current.empty()) chunks.push_back(quote_text(current));
                    current = parts[j];
                } else current = candidate;
            }
            if (!current.empty()) chunks.push_back(quote_text(current));
        }
        if (chunks.size() == 1) { out += chunks[0]; return; }
        if (level == 1) out += '(';
        for (size_t i = 0; i < chunks.size(); ++i) out += (i ? "\n" + std::string(size_t(indent), ' ') : "") + chunks[i];
        if (level == 1) out += ')';
    }
    void write(const Value& v, int indent, int allowance, int level) {
        const Deeper guard;
        step();
        const std::string flat = plain(v);
        ++level;
        if (int(characters(flat)) <= 80 - indent - allowance) { out += flat; return; }
        if (const Dict* d = v.dict(); d && !d->items.empty()) {
            out += '{';
            const auto all = sorted(*d);
            for (size_t i = 0; i < all.size(); ++i) {
                const std::string k = plain(all[i].first);
                if (i) out += ",\n" + std::string(size_t(indent) + 1, ' ');
                out += k + ": ";
                write(all[i].second, indent + 1 + int(characters(k)) + 2, i + 1 == all.size() ? allowance + 1 : 1, level);
            }
            out += '}';
        } else if (const Seq* s = v.seq(); s && s->kind <= Seq::Tuple && !s->v.empty()) {
            out += s->kind == Seq::List ? '[' : '(';
            const std::string close = s->kind == Seq::List ? "]" : s->v.size() == 1 ? ",)" : ")";
            for (size_t i = 0; i < s->v.size(); ++i) {
                if (i) out += ",\n" + std::string(size_t(indent) + 1, ' ');
                write(s->v[i], indent + 1, i + 1 == s->v.size() ? allowance + int(close.size()) : 1, level);
            }
            out += close;
        } else if (v.text() && !v.safe() && !v.as_text().empty()) text(v, indent, allowance, level);
        else out += flat;
    }
};
}  // namespace

std::string to_json(const Value& v, int indent) {
    if (indent > 100) fail("ValueError", "the indentation is too large");
    std::string out;
    write_json(out, v, indent, 0);
    return out;
}
std::string pretty(const Value& v) {
    Pretty p;
    p.write(v, 0, 0, 0);
    return p.out;
}

}  // namespace nbx::py
