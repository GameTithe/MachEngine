#pragma once

#include "engine/modules/catalog.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace maha::studio {

// Owned by the Studio UI thread. update receives parent-client pixels, zero when the Game tab is hidden.
class PlaySession {
public:
    PlaySession();
    ~PlaySession();
    PlaySession(const PlaySession&) = delete;
    PlaySession& operator=(const PlaySession&) = delete;

    void start(void* parent, const std::filesystem::path& project, const modules::Catalog& catalog,
               std::uint64_t revision);
    void update(int x, int y, int width, int height);
    void pause(bool paused);
    void step();
    void focus();
    std::uint32_t request_capture();
    std::vector<std::byte> capture_bmp(std::uint32_t id) const;
    void stop();
    bool active() const;
    bool paused() const;
    modules::Json state() const;

private:
    struct Session;
    std::unique_ptr<Session> session_;
    std::uint32_t capture_serial_{};
};

}
