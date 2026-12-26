#pragma once

#include "document.hpp"
#include <memory>

namespace maha::studio {
class AssetClient final {
public:
    AssetClient();
    ~AssetClient();
    void reset(const fs::path& root, std::string id);
    const Json& snapshot() const;
    bool pending() const;
    bool poll();
    void open();
    void invalidate();
    bool reconcile(const Json& records);
    void request(const Json& command, bool from_picker);
    Json state() const;
    Json query(const Json& arguments) const;
    static void validate(const Json& command);

private:
    void launch(const Json& command, bool from_picker, bool recovery);
    struct Data;
    std::unique_ptr<Data> data_;
};
}
