// What must be cleared up now and then: expired sessions, old changes and jobs. Done at start and once a day.
#pragma once
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

#include "core/db.hpp"

namespace nbx {

struct Cleared { std::int64_t sessions = 0, changes = 0, jobs = 0; };
Cleared keep_house(Db& db);  // and notes in the list of jobs what it did

// A copy of the database, its key file, settings and uploaded files, taken while the server runs: "<to>", "<to>.pepper" and so on.
void back_up(const std::string& database, const std::string& to);

class Housekeeper {
public:
    explicit Housekeeper(std::string database);
    ~Housekeeper();
    Housekeeper(const Housekeeper&) = delete;
    Housekeeper& operator=(const Housekeeper&) = delete;

private:
    std::mutex lock_;
    std::condition_variable changed_;
    bool stop_ = false;
    std::thread thread_;
};

}  // namespace nbx
