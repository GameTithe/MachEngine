#pragma once

#include "engine/modules/catalog.hpp"
#include <future>
#include <memory>
#include <stop_token>

namespace maha::studio {
using modules::Json;

struct Query {
    Json message;
    std::promise<Json> answer;
    std::atomic<bool> expired{};
};

class Bridge {
public:
    explicit Bridge(const std::string& id);
    ~Bridge();
    std::shared_ptr<Query> next();
private:
    struct Service;
    std::unique_ptr<Service> service_;
};

Json error_reply(std::string code, std::string message);
}
