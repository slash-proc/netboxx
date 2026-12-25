// A new, empty database and one-request-at-a-time changes to it.
#pragma once
#include <filesystem>
#include <optional>

#include "core/setup.hpp"
#include "core/write.hpp"
#include "check.hpp"

using namespace nbx;

struct Bench {
    std::string file;
    std::optional<Db> db_;
    std::optional<Catalog> cat_;
    User admin;
    std::optional<Store> store;
    Peppers peppers;
    int request = 0;

    explicit Bench(const std::string& root) : file((std::filesystem::temp_directory_path() / ("nbx-test-" + random_text(8) + ".sqlite")).string()) {
        create_database(file, root, "admin", "Correct-Horse-1");
        db_.emplace(file, Db::Mode::ReadWrite);
        cat_.emplace(root + "/spec/connections.json", *db_);
        admin = User::load(*db_, *cat_, 1);
        peppers = load_peppers(file);
        act_as(admin);
    }
    ~Bench() {
        store.reset(), cat_.reset(), db_.reset();
        for (const char* x : {"", "-wal", "-shm", ".pepper"}) std::filesystem::remove(file + x);
    }
    std::optional<User> passing;  // Store keeps only a reference
    void act_as(User&& u) { store.reset(), passing.emplace(std::move(u)), act_as(*passing); }
    void act_as(const User& u) { store.emplace(*cat_, *db_, u, Config::load(*db_)); }

    // The outcome is what f returns (a new id, or null), or {status, body}.
    template <class F> Json attempt(F&& f) {
        Transaction t(*db_);
        Writer w(*store, {store->viewer, "request-" + std::to_string(++request), ""});
        w.peppers = &peppers;
        try {
            const Json out = f(w);
            w.commit(t);
            return out;
        } catch (const Rejected& r) {
            store->forget();
            return {{"status", r.status}, {"body", r.body}};
        }
    }
    Json add(const char* key, const Json& in) { return attempt([&](Writer& w) -> Json { return w.create(cat_->at(key), in); }); }
    Json change(const char* key, const Json& id, const Json& in, bool partial = true) { return attempt([&](Writer& w) -> Json { w.update(cat_->at(key), id, in, partial); return nullptr; }); }
    Json drop(const char* key, const Json& id) { return attempt([&](Writer& w) -> Json { w.remove(cat_->at(key), id); return nullptr; }); }
    Json row(const char* key, const Json& id) { return store->get(cat_->at(key), id); }
    Json changes() { return db_->scalar("SELECT count(*) FROM core_objectchange"); }
    Json changes_now() { return db_->scalar("SELECT count(*) FROM core_objectchange WHERE request_id = ?1", {"request-" + std::to_string(request)}); }
};
