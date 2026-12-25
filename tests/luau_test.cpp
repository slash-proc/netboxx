// The sandbox plugin code runs in: what it offers, what it refuses, its limits.
#include <chrono>
#include <fstream>
#include <thread>

#include "bench.hpp"
#include "plugins/describe.hpp"
#include "plugins/luau.hpp"

namespace fs = std::filesystem;

struct Folder {  // a plugin in a new folder
    Plugin plugin;
    bool own = true;
    explicit Folder(const Plugin& on) : plugin(on), own(false) {}  // one that is on, with its folder
    explicit Folder(const std::string& name = "demo", Json may = Json::object()) {
        plugin.name = name;
        plugin.folder = (fs::temp_directory_path() / ("nbx-luau-" + random_text(8))).string();
        plugin.manifest = {{"name", name}, {"may", std::move(may)}};
        plugin.settings = {{"open", true}, {"size", 7}};
        fs::create_directory(plugin.folder);
    }
    ~Folder() {
        if (own) fs::remove_all(plugin.folder);
    }
    void write(const std::string& file, const std::string& text) { std::ofstream(plugin.folder + "/" + file, std::ios::binary | std::ios::trunc) << text; }
};

struct Run {
    Bench& b;
    Folder& f;
    double seconds = 5;
    bool may_write = true;

    Json call(const Handler& handler, const Loaded& code, std::vector<Json> args) {
        Transaction t(*b.db_);
        Writer w(*b.store, {b.store->viewer, "luau-" + std::to_string(++b.request), ""});
        w.peppers = &b.peppers;
        try {
            Json out = run_handler({f.plugin, *b.store, may_write ? &w : nullptr, seconds}, code, handler, args);
            w.commit(t);
            return out;
        } catch (...) {
            b.store->forget();
            throw;
        }
    }
    // The body of a page, as the only one of main.luau.
    Json eval(const std::string& body, const Json& req = Json::object()) {
        f.write("main.luau", "nbx.page('x/', {}, function(req) " + body + "\nend)\n");
        const auto code = load_code(f.plugin);
        return call(code->handlers.at(0), *code, {req});
    }
    // "kind: message" of what a body ends with, or what it returned.
    std::string ends(const std::string& body, const Json& req = Json::object()) {
        try {
            return "returned: " + eval(body, req).dump();
        } catch (const PluginRefusal& e) {
            return "refusal " + std::to_string(e.status) + ": " + e.what() + (e.field.empty() ? "" : " [" + e.field + "]");
        } catch (const PluginError& e) {
            return std::string("error: ") + e.what();
        } catch (const Rejected& e) {
            return "rejected " + std::to_string(e.status) + ": " + e.what();
        } catch (const BadRequest& e) {
            return std::string("bad request: ") + e.what();
        }
    }
};

template <class F> double timed(F&& f) {
    const auto start = std::chrono::steady_clock::now();
    f();
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}
// The order of the keys of an object says nothing.
static void same(const Json& got, const Json& want, const std::string& what) {
    ::same<nlohmann::json, nlohmann::json>(nlohmann::json::parse(got.dump()), nlohmann::json::parse(want.dump()), what);
}

static void has(const std::string& got, const std::string& part, const std::string& what) {
    ++checks;
    if (got.contains(part)) return;
    ++failures;
    std::println(stderr, "FAILED {}\n  got  {}\n  want ...{}...", what, got, part);
}

static void values(Run& r) {
    same(r.eval("return 1 + 2"), Json(3), "a whole number stays one");
    same(r.eval("return {a = 1.5, b = true, c = 'x', d = {}, e = {1, 2}, f = json.array({}), g = json.null}"),
         Json::parse(R"({"a":1.5,"b":true,"c":"x","d":{},"e":[1,2],"f":[],"g":null})"), "tables become JSON");
    same(r.eval("return"), Json(), "nothing returned");
    same(r.eval("return req.query.a[2], 2", {{"query", {{"a", {"1", "2"}}}}}), Json("2"), "the first value returned");
    same(r.eval("return {json.encode(req.body), json.encode(req.body.list), req.body.none == json.null, req.gone == nil, req.user.id}", {{"body", {{"list", Json::array()}, {"none", nullptr}}}, {"gone", nullptr}}),
         Json({R"({"list":[],"none":null})", "[]", true, true, 1}), "a request body keeps its nulls and empty lists");
    same(r.eval("local v = json.decode('{\"a\":[1,null,{}],\"b\":[]}') return {v, json.encode(v), #v.a}"),
         Json::parse(R"([{"a":[1,null,{}],"b":[]},"{\"a\":[1,null,{}],\"b\":[]}",3])"), "decode and encode");
    same(r.eval("return {[11] = 'a', [40] = 'b'}"), Json({{"11", "a"}, {"40", "b"}}), "numbers as keys become texts");
    has(r.ends("local t = {} t.t = t return t"), "nested too deeply", "a table in itself");
    has(r.ends("return 0/0"), "not a number", "NaN");
    has(r.ends("return '\\255'"), "UTF-8", "bytes that are no text");
    same(r.eval("return {file = '\\255\\0', name = 'x'}")["file"].get<std::string>(), std::string("\xff\0", 2), "a download may hold any bytes");
    has(r.ends("local s = string.rep('x', 10000000) local t = {} for i = 1, 50 do t[i] = s end return t"), "128 MB", "a huge result");
    has(r.ends("return function() end"), "cannot be a value", "a function as result");
    has(r.ends("json.decode('[' .. string.rep('[', 100000))"), "not valid JSON", "deep JSON");
    has(r.ends("return json.decode(string.rep('[', 40) .. string.rep(']', 40))"), "nested too deeply", "deeper than allowed");
    same(r.eval("return {nbx.setting('open'), nbx.setting('size'), nbx.user.name, nbx.user.superuser}"), Json({true, 7, "admin", true}), "settings and user");
    has(r.ends("nbx.setting('nothing')"), "no setting nothing", "unknown setting");
    has(r.eval("return nbx.now()").get<std::string>(), "T", "now");
}

static void sandbox(Run& r) {
    fs::create_directory(r.f.plugin.folder + "/static");
    r.f.write("static/a.bin", std::string("\0\xff!", 3));
    r.f.write("secret.txt", "secret");
    r.f.write("static/big", std::string((1 << 20) + 1, 'x'));
    fs::create_symlink(r.f.plugin.folder + "/secret.txt", r.f.plugin.folder + "/static/link");
    fs::create_directory_symlink(r.f.plugin.folder, r.f.plugin.folder + "/static/up");
    same(r.eval("local x = nbx.static('a.bin') return {#x, string.byte(x, 1, 3)}"), Json({3, 0, 255, 33}), "a static file, any bytes");
    same(r.eval("return {nbx.static('nothing') == nil, nbx.static('link') == nil, nbx.static('up/secret.txt') == nil, nbx.static('.') == nil}"), Json({true, true, true, true}), "nothing outside static/");
    for (const char* bad : {"nbx.static('../secret.txt')", "nbx.static('/etc/passwd')", "nbx.static('')", "nbx.static('big')"}) has(r.ends(bad), "error: main.luau:1:", std::string("refused: ") + bad);
    same(r.eval("return {type(debug), type(getfenv), type(setfenv), type(loadstring), type(newproxy), type(collectgarbage), type(io), type(load), type(dofile)}"),
         Json({"nil", "nil", "nil", "nil", "nil", "nil", "nil", "nil", "nil"}), "what is not there");
    same(r.eval("return {type(table.foreach), type(table.foreachi)}"), Json({"nil", "nil"}), "no foreach");
    same(r.eval("local k = {} for n in pairs(os) do table.insert(k, n) end table.sort(k) return k"), Json({"clock", "date", "difftime", "time"}), "os");
    for (const char* body : {"string.len = nil", "nbx.list = nil", "nbx.user.id = 2", "json.null = 1", "getmetatable('').__index = {}", "table.x = 1", "setmetatable(json.array({}), {})"})
        has(r.ends(body), "error: main.luau:1:", std::string("read-only: ") + body);
    has(r.ends("nbx.page('y/', {}, function() end)"), "registered at the top", "no registration inside");
    same(r.eval("return {{string.find('abcabc', 'ca')}, {('abcabc'):find('abc', 2)}, {string.find('a.b', '.', 1, true)}, {string.find('a.b', '%.')}, {string.find('ab', '')}, {string.find('ab', 'b', -1)}, string.find('ab', 'x') == nil, string.find('ab', '', 9) == nil}"),
         Json({{3, 4}, {4, 6}, {2, 2}, {2, 2}, {1, 0}, {2, 2}, true, true}), "string.find");
    same(r.eval("return {string.split('a, b, c', ', '), ('a,b'):split(','), string.split('ab', ''), string.split('', '--'), string.split('--a--', '--')}"),
         Json({{"a", "b", "c"}, {"a", "b"}, {"a", "b"}, {""}, {"", "a", ""}}), "string.split");
    same(r.eval("local u = {} for w in string.gmatch('ab cd', '[%a]+') do table.insert(u, w) end return {string.match('abc123', '[%d]+'), (string.gsub('a b', '[ ]', '_')), u}"),
         Json({"123", "a_b", {"ab", "cd"}}), "patterns with a [set]");
    same(r.eval("local a, b = {3, 1, 2}, {'b', 'c', 'a'} local m = {__lt = function(x, y) return x.n < y.n end} local c = {setmetatable({n = 2}, m), setmetatable({n = 1}, m)} "
                "local long = {string.rep('z', 2000), 'a'} table.sort(a) table.sort(b, function(x, y) return x > y end) table.sort(c) table.sort(long) return {a, b, c[1].n, #long[1]}"),
         Json({{1, 2, 3}, {"c", "b", "a"}, 1, 1}), "table.sort");
    has(r.ends("table.sort({1, string.rep('x', 2000)})"), "attempt to compare", "table.sort of what has no order");
    has(r.ends("require('../x')"), "./name", "no way out");
    has(r.ends("require('./main')"), "there is no file", "not main");
    has(r.ends("require('other')"), "./name", "only ./name");
    has(r.ends("error('boom')"), "main.luau:1: boom", "line numbers");
    has(r.ends("error({})"), "main.luau: an error that is not a text", "an error that is a table");
    same(r.eval("local ok, e = pcall(error, 'mine') return {ok, e}"), Json({false, "mine"}), "own errors can be caught");

    // Nothing stays from one call to the next: neither globals nor locals of the file.
    r.f.write("main.luau", "local seen = 0\nnbx.page('x/', {}, function() seen += 1 count = (count or 0) + 1 return {seen, count} end)\n");
    auto code = load_code(r.f.plugin);
    for (int i = 0; i < 3; ++i) same(r.call(code->handlers.at(0), *code, {Json::object()}), Json({1, 1}), "each call starts afresh");
    yes(load_code(r.f.plugin) == code, "unchanged files are not compiled again");

    // Modules, and a change of a file
    r.f.write("util.luau", "local n = ... return {two = function() return 2 end}\n");
    r.f.write("main.luau", "local u = require('./util')\nnbx.page('x/', {title = 'T', needs = {'dcim.view_site'}}, function() return u.two() + require('./util').two() end)\n");
    code = load_code(r.f.plugin);
    same(code->handlers.at(0).options, Json({{"needs", {"dcim.view_site"}}, {"title", "T"}}), "options");
    same(r.call(code->handlers.at(0), *code, {Json::object()}), Json(4), "require");
    const auto old = code;
    r.f.write("util.luau", "return {two = function() return 20 end}\n");
    code = load_code(r.f.plugin);
    same(r.call(code->handlers.at(0), *code, {Json::object()}), Json(40), "a changed file is read again");
    same(r.call(old->handlers.at(0), *old, {Json::object()}), Json(4), "the old code stays usable");
    r.f.write("util.luau", "return require('./util')");
    code = nullptr;
    throws<PluginError>([&] { load_code(r.f.plugin); }, "a file that requires itself");
    r.f.write("util.luau", "x = (\n");
    try { load_code(r.f.plugin); yes(false, "syntax error"); } catch (const PluginError& e) { has(e.what(), "util.luau:2:", "where a module does not compile"); }
    fs::remove(r.f.plugin.folder + "/util.luau");
    r.f.write("main.luau", "\nnbx.page(");
    try { load_code(r.f.plugin); yes(false, "syntax error"); } catch (const PluginError& e) { has(e.what(), "main.luau:2:", "where main does not compile"); }
    for (const char* bad : {"nbx.page('/x', function() end)", "nbx.tab('device', {}, function() end)", "nbx.api('TRACE', 'x/', function() end)",
                            "nbx.page('x/', function() end) nbx.page('x/', function() end)", "nbx.page('x/', {})"}) {
        r.f.write("main.luau", bad);
        throws<PluginError>([&] { load_code(r.f.plugin); }, bad);
    }
    r.f.write("real.txt", "nbx.page('x/', function() end)");
    fs::remove(r.f.plugin.folder + "/main.luau");
    fs::create_symlink(r.f.plugin.folder + "/real.txt", r.f.plugin.folder + "/main.luau");
    throws<PluginError>([&] { load_code(r.f.plugin); }, "a link is not followed");
    fs::remove(r.f.plugin.folder + "/main.luau");
    yes(load_code(r.f.plugin)->handlers.empty(), "no main.luau, nothing offered");

    // The kinds, and before_save
    r.f.write("main.luau", R"(
nbx.api("PATCH", "stock/", function(req) return {status = 201, json = {got = req.body}} end)
nbx.tab("dcim.device", {label = "S", path = "shop"}, function(req, device) return {template = "t.html", data = {name = device.name}} end)
nbx.panel("dcim.device", {place = "bottom"}, function(req, device) return nil end)
nbx.before_save("shop.item", function(new, old)
    if new.count > 10 then nbx.refuse("Too many", "count") end
    new.count += 1
    new.gone = nil
    new.sites = {}
    new.other = json.null
    new.tags[1] = nil
    new.added = old == nil and "new" or old.name
end)
nbx.after_save("shop.item", function(new, old) end)
nbx.before_delete("shop.item", function(old) end)
)");
    code = load_code(r.f.plugin);
    same(code->handlers.size(), size_t(6), "six functions");
    same(int(code->handlers.at(0).kind), int(Handler::Api), "kind");
    same(code->handlers.at(0).method, "PATCH", "method");
    same(r.call(code->handlers.at(0), *code, {{{"body", {{"a", nullptr}}}}}), Json({{"json", {{"got", {{"a", nullptr}}}}}, {"status", 201}}), "api");
    same(r.call(code->handlers.at(1), *code, {Json::object(), {{"name", "d1"}}}), Json({{"data", {{"name", "d1"}}}, {"template", "t.html"}}), "tab");
    same(r.call(code->handlers.at(2), *code, {Json::object(), {{"name", "d1"}}}), Json(), "panel with nothing");
    const Json object{{"count", 2}, {"gone", "x"}, {"sites", {1}}, {"other", 5}, {"tags", {3}}, {"empty", nullptr}};
    Json saved = r.call(code->handlers.at(3), *code, {object, nullptr});
    same(saved, Json({{"added", "new"}, {"count", 3}, {"sites", Json::array()}, {"tags", Json::array()}, {"other", nullptr}, {"gone", nullptr}, {"empty", nullptr}}), "what before_save leaves");
    try {
        r.call(code->handlers.at(3), *code, {{{"count", 11}}, nullptr});
        yes(false, "refused");
    } catch (const PluginRefusal& e) { same(Json({e.status, e.what(), e.field}), Json({400, "Too many", "count"}), "refusal"); }
}

static void limits(Run& r) {
    r.seconds = 0.3;
    const auto stops = [&](const std::string& body, const std::string& part, double most, const std::string& what) {
        std::string got;
        const double took = timed([&] { got = r.ends(body); });
        has(got, part, what);
        yes(took < most, what + ": took " + std::to_string(took));
    };
    stops("while true do end", "main.luau:1: took longer than 0.3 s", 0.8, "an endless loop");
    stops("while true do pcall(function() while true do end end) end", "took longer", 0.8, "a loop around pcall");
    stops("local function f() while true do end end while true do local ok = pcall(f) end", "took longer", 0.8, "a loop that catches");
    stops("pcall(function() while true do end end) return 'kept going'", "took longer", 0.8, "a caught timeout still fails");
    stops("local co = coroutine.wrap(function() while true do end end) co()", "took longer", 0.8, "a loop in a coroutine");
    stops("while true do coroutine.resume(coroutine.create(function() while true do end end)) end", "took longer", 0.8, "coroutines in a loop");
    stops("local t = {3, 2, 1} table.sort(t, function(a, b) while true do end end) return t", "took longer", 0.8, "a loop in the comparison of table.sort");
    // Library functions that would run for hours without looking at the clock
    const std::string two_long = "local a, b = string.rep('x', 5000000) .. 'a', string.rep('x', 5000000) .. 'b' local t = {} for i = 1, 300000 do t[i] = i % 2 == 0 and a or b end ";
    stops(two_long + "table.sort(t) return 1", "took longer", 2, "table.sort of long texts");
    stops(two_long + "pcall(table.sort, t) return 1", "took longer", 2, "a caught table.sort");
    stops("local m, s = {__lt = json.encode}, string.rep('x', 1000000) local t = {} for i = 1, 100000 do t[i] = setmetatable({s}, m) end table.sort(t) return 1", "took longer", 2,
          "table.sort with a comparison written in C");
    stops("local e = table.create(1000000) return table.create(500000, e)", "took longer", 2, "a result of many empty tables");
    stops("local e = table.create(1000000) return pcall(json.encode, table.create(500000, e))", "took longer", 2, "json.encode of many empty tables");
    for (const char* f : {"find", "match", "gmatch", "gsub"})
        has(r.ends("local s = string.rep('a', 10000000) string." + std::string(f) + "(s, '[' .. string.rep('b', 10000) .. 'a]*x', '')"), "too long together", std::string("a huge [set], string.") + f);
    stops("local t = {3, 2, 1} pcall(table.sort, t, function(a, b) while true do end end) return t", "took longer", 0.8, "the same, caught");
    stops("return string.find(string.rep('a', 100000), '.*.*.*.*x')", "took longer", 1.5, "a pattern that explodes");
    stops("return string.match(string.rep('a', 1000), '(.-)(.-)(.-)(.-)(.-)x')", "took longer", 1.5, "a lazy pattern that explodes");
    stops("local function f(n) return f(n + 1) + 1 end return f(1)", "stack overflow", 0.8, "deep recursion");
    stops("local function f() local ok, e = pcall(f) return e end return f()", "returned", 0.8, "recursion through pcall");
    r.seconds = 5;
    stops("local t = {} local i = 0 while true do i += 1 t[i] = string.rep('x', 1000000) .. i end", "128 MB", 3, "endless memory");
    stops("pcall(string.rep, 'x', 1000000000) return 'kept going'", "128 MB", 1, "a huge string.rep, caught");
    stops("return #string.rep('x', 2000000000)", "too large", 1, "a huge string.rep");
    stops("return #table.create(100000000, 1)", "overflow", 1, "a huge table.create");
    stops("return buffer.len(buffer.create(1000000000))", "128 MB", 1, "a huge buffer");
    stops("local s = 'x' while true do s = s .. s end", "128 MB", 3, "doubling a string");
    same(r.eval("return #string.rep('x', 1000000)"), Json(1000000), "after that, all is well");

    // Loops inside C that no interrupt reaches: as large as the memory allows.
    const auto measured = [&](const char* what, const std::string& body) {
        std::string got;
        const double took = timed([&] { got = r.ends(body); });
        std::println("  {:<34} {:6.2f} s  {}", what, took, got.substr(0, 90));
        yes(took < 20, std::string(what) + " ends");
    };
    measured("table.sort, 4 million numbers", "local t = table.create(4000000, 0) for i = 1, #t do t[i] = (i * 7919) % 100003 end table.sort(t) return t[1]");
    measured("table.concat, 100 MB", "local t = table.create(100, string.rep('x', 1000000)) return #table.concat(t)");
    measured("table.create, 6 million", "return #table.create(6000000, 1)");
    measured("string.rep, 60 MB", "return #string.rep('x', 60000000)");
    measured("string.find plain, worst case", "local s = string.rep('a', 40000000) return string.find(s, string.rep('a', 20000) .. 'b', 1, true)");
    measured("string.match, [set] at the bound", "local s = string.rep('a', 1000000) return string.match(s, '[' .. string.rep('b', 190) .. 'a]*x')");
    measured("string.split, worst case", "local s = string.rep('a', 40000000) return #string.split(s, string.rep('a', 20000) .. 'b')");
    measured("table.move over an empty table", "table.move({}, 1, 2000000000, 2) return 1");
    measured("buffer.fill, 120 MB", "local b = buffer.create(120000000) buffer.fill(b, 0, 1) return 1");
    measured("string.format, 1000 times 1 MB", "local s = string.rep('x', 1000000) for i = 1, 1000 do local x = string.format('%s', s) end return 1");
}

static void together(Run& r, Bench& b) {
    r.f.write("main.luau", "nbx.page('x/', {}, function(req) local t = {} for i = 1, 1000 do t[i] = req.n * i end return t[1000] end)\nnbx.page('empty/', {}, function() end)\n");
    const auto code = load_code(r.f.plugin);
    std::vector<std::thread> threads;
    std::atomic<int> wrong = 0;
    for (int n = 1; n <= 8; ++n)
        threads.emplace_back([&, n] {
            Db db(b.file);
            Store store(*b.cat_, db, b.admin);
            for (int i = 0; i < 200; ++i) {
                const auto again = load_code(r.f.plugin);
                if (run_handler({r.f.plugin, store}, *again, again->handlers.at(0), {{{"n", n}}}) != n * 1000) ++wrong;
            }
        });
    for (auto& t : threads) t.join();
    same(wrong.load(), 0, "8 threads");

    constexpr int calls = 5000;
    const double took = timed([&] {
        for (int i = 0; i < calls; ++i) run_handler({r.f.plugin, *b.store}, *code, code->handlers.at(1), {Json::object()});
    });
    const double found = timed([&] {
        for (int i = 0; i < calls; ++i) load_code(r.f.plugin);
    });
    std::println("  empty handler: {:.3f} ms a call, {:.0f} calls a second; load_code unchanged: {:.3f} ms", took * 1000 / calls, calls / took, found * 1000 / calls);
    yes(took / calls < 0.001, "an empty handler is quick");
}

// --- objects and rights ---

static const char* shop = R"(
name: shop
title: Shop
version: 1.0.0
may:
  view: [dcim.site, dcim.region, dcim.device, dcim.devicerole, dcim.devicetype, dcim.manufacturer, dcim.interface, dcim.cable, dcim.cabletermination, extras.tag, wireless.wirelesslan]
  add: [dcim.site]
  change: [dcim.site]
  delete: [dcim.site]
models:
  item:
    label: item
    label_plural: items
    path: items
    display: "{name}"
    fields:
      name: {type: text, max: 100, required: true}
      site: {type: link, to: dcim.site, on_delete: cascade}
      sites: {type: links, to: dcim.site}
  note:
    private: true
    label: note
    label_plural: notes
    path: notes
    display: "{name}"
    fields:
      name: {type: text, max: 100, required: true}
      owner: {type: integer}
      user: {type: link, to: users.user}
      site: {type: link, to: dcim.site, on_delete: clear}
)";
static const char* other = R"(
name: other
title: Other
version: 1.0.0
may:
  view: [shop.note, shop.item]
  add: [shop.note]
)";

static User with(const Bench& b, const std::vector<std::pair<std::string, Json>>& grants) {
    User u = b.admin;
    u.superuser = false;
    for (const auto& [name, constraint] : grants) u.grants[name].push_back(constraint);
    return u;
}

static void objects(Bench& b, Folder& f, Folder& stranger) {
    Run r{b, f};
    Db& db = *b.db_;
    const auto add = [&](const char* key, const Json& in) {
        const Json id = b.add(key, in);
        if (!id.is_number()) yes(false, std::string("made ") + key + ": " + id.dump());
        return id;
    };
    const Json region = add("dcim.region", {{"name", "North"}, {"slug", "north"}});
    const Json red = add("extras.tag", {{"name", "Red"}, {"slug", "red"}});
    add("extras.customfield", {{"name", "floor"}, {"type", "integer"}, {"object_types", {"dcim.site"}}});
    const Json a = add("dcim.site", {{"name", "A"}, {"slug", "a"}, {"region", region}, {"tags", {red}}, {"custom_fields", {{"floor", 3}}}});
    const Json hidden = add("dcim.site", {{"name", "Hidden"}, {"slug", "hidden"}});
    const Json maker = add("dcim.manufacturer", {{"name", "M"}, {"slug", "m"}});
    const Json type = add("dcim.devicetype", {{"manufacturer", maker}, {"model", "T"}, {"slug", "t"}});
    const Json role = add("dcim.devicerole", {{"name", "Role"}, {"slug", "role"}, {"color", "00ff00"}});
    const Json d1 = add("dcim.device", {{"name", "d1"}, {"site", a}, {"device_type", type}, {"role", role}});
    const Json d2 = add("dcim.device", {{"name", "d2"}, {"site", hidden}, {"device_type", type}, {"role", role}});
    const Json i1 = add("dcim.interface", {{"device", d1}, {"name", "e1"}, {"type", "1000base-t"}});
    const Json i2 = add("dcim.interface", {{"device", d2}, {"name", "e2"}, {"type", "1000base-t"}});
    const Json cable = add("dcim.cable", {{"a_terminations", {{{"object_type", "dcim.interface"}, {"object_id", i1}}}}, {"b_terminations", {{{"object_type", "dcim.interface"}, {"object_id", i2}}}}});
    const Json ids{{"a", a}, {"hidden", hidden}, {"d1", d1}, {"d2", d2}, {"i1", i1}, {"i2", i2}, {"red", red}, {"cable", cable}};

    const auto run = [&](const std::string& body) { return r.eval(body, ids); };
    const auto ends = [&](const std::string& body) { return r.ends(body, ids); };
    const auto sites = [&] { return db.scalar("SELECT count(*) FROM dcim_site").get<int>(); };

    // Keys and passwords are nowhere, also for the administrator
    const Json wlan = add("wireless.wirelesslan", {{"ssid", "w"}, {"auth_type", "wpa-personal"}, {"auth_psk", "hunter22"}});
    const Json seen = run("return {nbx.get('wireless.wirelesslan', " + std::to_string(wlan.get<int>()) + "), nbx.list('wireless.wirelesslan')}");
    yes(seen.dump().contains("\"ssid\":\"w\"") && !seen.dump().contains("auth_psk") && !seen.dump().contains("hunter22"), "no auth_psk in get and list: " + seen.dump());
    for (const char* bad : {"nbx.list('wireless.wirelesslan', {fields = {'auth_psk'}})", "nbx.count('wireless.wirelesslan', {auth_psk = 'hunter22'})", "nbx.list('wireless.wirelesslan', {filter = {auth_psk__ic = 'h'}})",
                            "nbx.list('wireless.wirelesslan', {order = 'auth_psk'})", "nbx.list('wireless.wirelesslan', {order = '-auth_psk'})"})
        yes(!ends(bad).starts_with("returned"), std::string("refused: ") + bad);

    // As the administrator
    Json got = run("return nbx.get('dcim.site', req.a)");
    same(Json{got["name"], got["display"], got["region"], got["status"], got["tags"], got["custom_fields"]}, Json{"A", "A", region, "active", {red}, {{"floor", 3}}}, "get");
    same(run("return nbx.get('dcim.site', 999) == nil"), Json(true), "get of nothing");
    same(run("return {nbx.count('dcim.site'), nbx.count('dcim.site', {name = 'A'}), nbx.count('dcim.site', {id = {}}), nbx.count('dcim.site', {id = {req.a, req.hidden}})}"), Json({2, 1, 0, 2}), "count");
    same(run("return nbx.list('dcim.device', {fields = {'name', 'site.name', 'site.region.name', 'role.color', 'site', 'site.display'}, order = 'name'})"),
         Json::array({{{"name", "d1"}, {"site.name", "A"}, {"site.region.name", "North"}, {"role.color", "00ff00"}, {"site", a}, {"site.display", "A"}},
                      {{"name", "d2"}, {"site.name", "Hidden"}, {"role.color", "00ff00"}, {"site", hidden}, {"site.display", "Hidden"}}}),
         "fields and links");
    same(run("return nbx.list('dcim.site', {filter = {name = 'none'}})"), Json::array(), "an empty list stays a list");
    same(run("local t = {} for i = 1, 10000 do t[i] = i end return {#nbx.list('dcim.device', {filter = {id = t}}), #nbx.list('dcim.device', {filter = {site_id = t}}), nbx.count('dcim.device', {id = t})}"),
         Json({2, 2, 2}), "lists of thousands of ids");
    same(run("return {#nbx.list('dcim.device', {filter = {site_id = {}}}), #nbx.list('dcim.device', {limit = 1}), #nbx.list('dcim.device', {limit = 5, offset = 1})}"), Json({0, 1, 1}), "empty filter, limit, offset");
    same(run("return nbx.list('dcim.device', {order = '-name', fields = {'name'}})"), Json::array({{{"name", "d2"}}, {{"name", "d1"}}}), "order");
    for (const char* bad : {"nbx.count('dcim.site', {nme = 'A'})", "nbx.count('dcim.site', {limit = 1})", "nbx.list('dcim.site', {filter = {nothing = {}}})", "nbx.count('dcim.site', {name = ''})",
                            "nbx.count('dcim.site', {name = {'  '}})"})
        yes(!ends(bad).starts_with("returned"), std::string("refused: ") + bad);
    for (const char* bad : {"nbx.list('dcim.site', {fields = {'nothing'}})", "nbx.list('dcim.site', {fields = {'name.more'}})", "nbx.list('dcim.site', {order = 'region__name'})",
                            "nbx.list('dcim.site', {fields = {'_name'}})", "nbx.list('dcim.site', {wrong = 1})", "nbx.get('dcim.nothing', 1)", "nbx.get('users.user', 1)", "nbx.list('users.token')",
                            "nbx.list('extras.webhook')", "nbx.list('core.configrevision')", "nbx.list('core.objectchange')", "nbx.list('dcim.site', {fields = {'owner.name'}})", "nbx.create('users.user', {})",
                            "nbx.get('dcim.rack', 1)", "nbx.create('dcim.region', {name = 'x', slug = 'x'})", "nbx.create('dcim.cabletermination', {})", "nbx.paths('dcim.site', {1})"})
        has(ends(bad), "error: main.luau:1:", std::string("refused: ") + bad);
    same(run("return {nbx.can('view', 'dcim.site'), nbx.href('dcim.site', req.a), nbx.user.id}"), Json({true, "/dcim/sites/" + std::to_string(a.get<int>()) + "/", 1}), "can, href, user");
    same(run("return nbx.list('dcim.cabletermination', {filter = {cable_id = req.cable}, order = 'id', fields = {'cable', 'cable_end', 'termination_type', 'termination_id', 'device', 'device.name'}})"),
         Json::array({{{"cable", cable}, {"cable_end", "A"}, {"termination_type", "dcim.interface"}, {"termination_id", i1}, {"device", d1}, {"device.name", "d1"}},
                      {{"cable", cable}, {"cable_end", "B"}, {"termination_type", "dcim.interface"}, {"termination_id", i2}, {"device", d2}, {"device.name", "d2"}}}),
         "cable ends");
    same(run("local p = nbx.paths('dcim.interface', {req.i1, req.i2, 999}) return {p[req.i1], p[req.i2], p[999] == nil}"),
         Json({{{{"type", "dcim.interface"}, {"id", i2}}}, {{{"type", "dcim.interface"}, {"id", i1}}}, true}), "where paths end");

    // Writing
    const int before = sites();
    same(run("local id = nbx.create('dcim.site', {name = 'B', slug = 'b', tags = {}}) nbx.update('dcim.site', id, {description = 'x'}) return nbx.get('dcim.site', id).description"), Json("x"), "create and update");
    same(sites(), before + 1, "saved");
    same(run("nbx.delete('dcim.site', nbx.list('dcim.site', {filter = {name = 'B'}})[1].id) return nbx.count('dcim.site')"), Json(before), "delete");
    has(ends("nbx.create('dcim.site', {name = 'C', slug = 'c'}) error('later')"), "later", "a mistake after a change");
    has(ends("nbx.create('dcim.site', {name = 'C', slug = 'c'}) nbx.refuse('no')"), "refusal 400: no", "a refusal after a change");
    has(ends("nbx.create('dcim.site', {name = 'C', slug = 'c'}) while true do end"), "took longer", "no time after a change");
    has(ends("nbx.create('dcim.site', {name = 'C', slug = 'c'}) pcall(nbx.create, 'dcim.site', {name = 'C'}) return 'fine'"), "rejected 400", "a refused write cannot be caught away");
    has(ends("pcall(nbx.create, 'dcim.site', {name = 'C'}) nbx.create('dcim.site', {name = 'C', slug = 'c'}) return 'fine'"), "rejected 400", "nothing is written after it");
    has(ends("pcall(nbx.refuse, 'no') return 'fine'"), "refusal 400: no", "a caught refusal");
    same(sites(), before, "none of this left anything");
    r.may_write = false;
    has(ends("nbx.create('dcim.site', {name = 'C', slug = 'c'})"), "may not change anything", "no writer, no write");
    has(ends("nbx.create('shop.note', {name = 'n'})"), "may not change anything", "no writer, no private write");
    r.may_write = true;

    // A person who sees site A only, with what is on it
    b.act_as(with(b, {{"view dcim.site", {{"name", "A"}}}, {"view dcim.device", {{"site__name", "A"}}}, {"view dcim.interface", {{"device__site__name", "A"}}}, {"view dcim.cable", nullptr},
                      {"view dcim.cabletermination", nullptr}}));
    same(run("return {nbx.count('dcim.site'), #nbx.list('dcim.site'), nbx.get('dcim.site', req.hidden) == nil, nbx.count('dcim.device'), nbx.get('dcim.device', req.d2) == nil}"),
         Json({1, 1, true, 1, true}), "hidden objects do not appear");
    same(run("return nbx.list('dcim.site', {filter = {id = {req.a, req.hidden}}, fields = {'name', 'region', 'region.name'}})"), Json::array({{{"name", "A"}, {"region", region}}}), "what a link leads to is hidden too");
    same(run("local t = {} for i = 1, 200 do t[i] = i end return #nbx.list('dcim.site', {filter = {id = t}})"), Json(1), "long lists under rights");
    same(run("return nbx.list('dcim.cabletermination', {fields = {'termination_id', 'device.name'}})"), Json::array({{{"termination_id", i1}, {"device.name", "d1"}}}), "only the visible cable end");
    same(run("local p = nbx.paths('dcim.interface', {req.i1, req.i2}) return {p[req.i1] == nil, p[req.i2] == nil}"), Json({true, true}), "no hidden ends");
    same(run("return {nbx.can('view', 'dcim.site'), nbx.can('add', 'dcim.site'), nbx.can('view', 'dcim.region')}"), Json({true, false, false}), "can tells the truth");
    same(run("return nbx.list('dcim.site', {action = 'change'})"), Json::array(), "nothing may be changed");
    has(ends("nbx.create('dcim.site', {name = 'C', slug = 'c'})"), "rejected 403", "no right to add");
    has(ends("nbx.update('dcim.site', req.a, {description = 'y'})"), "rejected 403", "no right to change");
    has(ends("nbx.delete('dcim.site', req.a)"), "rejected 403", "no right to delete");
    b.act_as(with(b, {{"view dcim.site", nullptr}, {"add dcim.site", {{"name__startswith", "Mine"}}}, {"change dcim.site", {{"name", "A"}}}}));
    has(ends("nbx.create('dcim.site', {name = 'Mine', slug = 'mine'}) nbx.create('dcim.site', {name = 'Theirs', slug = 'theirs'})"), "rejected 403", "constraints of add");
    has(ends("nbx.update('dcim.site', req.hidden, {description = 'y'})"), "rejected 404", "constraints of change");
    has(ends("nbx.update('dcim.site', req.a, {name = 'Z'})"), "rejected 403", "not out of what may be changed");
    same(sites(), before, "nothing of it stayed");
    b.act_as(with(b, {{"view dcim.cable", nullptr}}));
    same(run("return #nbx.list('dcim.cabletermination')"), Json(0), "a cable without a port to see");
    b.act_as(with(b, {{"view dcim.interface", nullptr}}));
    same(run("return #nbx.list('dcim.cabletermination')"), Json(0), "a port without its cable");

    // Private types of the plugin: its code reaches them without permissions, for reading and, with someone signed in, writing
    b.act_as(with(b, {}));
    same(run("local id = nbx.create('shop.note', {name = 'n', owner = nbx.user.id, site = req.a}) nbx.update('shop.note', id, {name = 'm'}) return {nbx.get('shop.note', id).name, nbx.count('shop.note'), "
             "nbx.list('shop.note', {filter = {owner = nbx.user.id}, fields = {'name', 'site', 'site.name'}}), nbx.can('view', 'shop.note'), nbx.can('add', 'shop.note'), nbx.href('shop.note', id) == nil}"),
         Json({"m", 1, {{{"name", "m"}, {"site", a}}}, false, false, true}), "private: no permission needed, links still need it, can tells the truth");
    same(db.scalar("SELECT user_name FROM core_objectchange ORDER BY id DESC LIMIT 1"), Json("admin"), "the change log names the person");
    same(run("nbx.create('shop.note', {name = 'mine', user = nbx.user.id}) local x = nbx.list('shop.note', {filter = {user_id = nbx.user.id}, fields = {'id', 'user'}}) nbx.delete('shop.note', x[1].id) "
             "return {#x, x[1].user}"),
         Json({1, 1}), "a private type may link to the person, who has no right to see users");
    has(ends("nbx.create('shop.item', {name = 'i'})"), "rejected 403", "an own type that is not private needs permission");
    has(ends("nbx.create('shop.note', {name = 'o'}) nbx.create('dcim.site', {name = 'C', slug = 'c'})"), "rejected 403", "a private write gives nothing to the next one");
    same(db.scalar("SELECT count(*) FROM shop_note"), Json(1), "and was taken back with it");
    same(run("local id = nbx.list('shop.note')[1].id nbx.delete('shop.note', id) return nbx.count('shop.note')"), Json(0), "private delete");
    User nobody = with(b, {});
    nobody.id = 0, nobody.name = "";
    b.act_as(nobody);
    same(run("return nbx.count('shop.note')"), Json(0), "nobody may read");
    has(ends("nbx.create('shop.note', {name = 'n'})"), "rejected 403", "but not write");
    b.act_as(b.admin);

    // Another plugin does not reach them, whatever its plugin.yaml asks for
    Run o{b, stranger};
    for (const char* bad : {"return nbx.count('shop.note')", "return nbx.get('shop.note', 1)", "return nbx.list('shop.note')", "nbx.create('shop.note', {name = 'x'})", "return nbx.can('view', 'shop.note')",
                            "return nbx.href('shop.note', 1)"})
        has(o.ends(bad), "there is no type shop.note", std::string("another plugin: ") + bad);
    same(o.eval("return nbx.count('shop.item')"), Json(0), "what it lists it may use");
    has(o.ends("return nbx.count('dcim.site')"), "does not list dcim.site under may view", "only what plugin.yaml lists");

    // An own type that is not private, with a list of links
    same(run("local id = nbx.create('shop.item', {name = 'i', site = req.a, sites = {req.a, req.hidden}}) local x = nbx.get('shop.item', id) nbx.update('shop.item', id, {sites = {}}) "
             "return {x.display, x.sites, nbx.get('shop.item', id).sites, nbx.list('shop.item', {fields = {'site.name'}})}"),
         Json({"i", {a, hidden}, Json::array(), {{{"site.name", "A"}}}}), "own type");

    // Many rows
    const auto columns = [&](const std::string& table) {
        std::string out;
        for (const Json& c : db.query("SELECT name FROM pragma_table_info(?1) WHERE name <> 'id'", {table})) out += (out.empty() ? "" : ",") + c["name"].get<std::string>();
        return out;
    };
    const std::string into = columns("dcim_device");
    std::string from = "," + into + ",";
    from.replace(from.find(",name,"), 6, ",name || '-' || n.i,");
    from = from.substr(1, from.size() - 2);
    db.query("WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 9998) INSERT INTO dcim_device (" + into + ") SELECT " + from + " FROM n, dcim_device WHERE name = 'd1'");
    b.store->forget();
    f.write("main.luau", "nbx.page('x/', {}, function() return #nbx.list('dcim.device', {fields = {'id', 'name', 'site.name', 'role.color'}}) end)\n");
    const auto code = load_code(f.plugin);
    r.seconds = 30;
    for (const bool admin : {true, false}) {
        if (!admin) b.act_as(with(b, {{"view dcim.site", nullptr}, {"view dcim.devicerole", nullptr}, {"view dcim.device", {{"name__startswith", "d"}}}}));
        Json n;
        const double took = timed([&] { n = r.call(code->handlers.at(0), *code, {Json::object()}); });
        same(n, Json(10000), "all rows");
        std::println("  nbx.list of 10,000 rows with two links{}: {:.2f} s", admin ? "" : ", with constraints", took);
    }
    b.act_as(b.admin);
}

int main(int, char** argv) {
    const fs::path home = fs::temp_directory_path() / ("nbx-luau-" + random_text(8));
    try {
        for (const auto& [name, yaml] : {std::pair{"shop", shop}, {"other", other}}) {
            fs::create_directories(home / "plugins" / name);
            std::ofstream(home / "plugins" / name / "plugin.yaml") << yaml;
        }
        Settings settings;
        settings.plugins = {"shop", "other"};
        use_plugins(home.string(), (home / "db").string(), settings);
        describe_plugins();
        Bench b(argv[1]);
        prepare_plugin_tables(*b.db_);
        b.cat_.emplace(std::string(argv[1]) + "/spec/connections.json", *b.db_);
        b.admin = User::load(*b.db_, *b.cat_, 1);
        b.act_as(b.admin);
        Folder f;
        Run r{b, f};
        values(r);
        sandbox(r);
        limits(r);
        together(r, b);
        Folder on(*find_plugin("shop")), stranger(*find_plugin("other"));
        objects(b, on, stranger);
    } catch (const std::exception& e) {
        std::println(stderr, "FAILED with {}", e.what());
        ++failures;
    }
    fs::remove_all(home);
    return report();
}
