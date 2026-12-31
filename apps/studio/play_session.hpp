#pragma once

#include "engine/modules/catalog.hpp"
#include "engine/commands/native_game.hpp"
#include "engine/save/slot.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace maha::studio {

// Owned by the Studio UI thread. update receives parent-client pixels, zero when the Game tab is hidden.
class PlaySession {
public:
    explicit PlaySession(save::Slot slot = {});
    ~PlaySession();
    PlaySession(const PlaySession&) = delete;
    PlaySession& operator=(const PlaySession&) = delete;

    void start(void* parent, const std::filesystem::path& project, const modules::Catalog& catalog,
               std::uint64_t revision, commands::NativeAccess access = {});
    void update(int x, int y, int width, int height);
    void pause(bool paused);
    void step();
    void focus();
    void begin_reload(const std::filesystem::path& root, const modules::Json& candidate,
                      const modules::Json& lock, const modules::Json& receipt);
    bool reloading() const;
    bool reload_ready() const;
    void commit_reload();
    void cancel_reload();
    void quick_save();
    void quick_load();
    bool persisting() const;
    std::uint32_t request_capture();
    std::vector<std::byte> capture_bmp(std::uint32_t id) const;
    void stop();
    bool active() const;
    bool paused() const;
    modules::Json state() const;

private:
    struct Session;
    struct Reload;
    struct Persistence;
    struct Project;
    void freeze();
    void begin_swap(std::unique_ptr<Reload> reload);
    void update_persistence();
    void require_slot() const;
    void update_reload(int x, int y, int width, int height);
    void reject_reload(std::string error);
    void retire(std::unique_ptr<Session> session);
    std::unique_ptr<Session> session_;
    std::unique_ptr<Reload> reload_;
    save::Slot slot_;
    std::shared_ptr<const Project> project_;
    std::unique_ptr<Persistence> persistence_;
    std::vector<std::unique_ptr<Session>> retiring_;
    std::uint32_t capture_serial_{};
    std::uint32_t reload_serial_{};
};

}
