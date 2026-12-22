#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "engine/contracts/arena_checkpoint.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <new>
#include <stdexcept>
#include <type_traits>

namespace maha::studio::detail {

struct View {
    int x{}, y{}, width{}, height{};
    bool pause{}, staging{};
    std::uint32_t steps{}, focus{}, capture{}, freeze{};
};

struct Capture {
    std::uint32_t id{}, width{}, height{}, bytes{};
    std::uint64_t tick{};
    char error[96]{};
};

using Checkpoint = arena::Checkpoint;

struct Frame {
    std::uint64_t tick{}, round_tick{}, world_epoch{}, submitted_frames{}, resizes{};
    DWORD pid{};
    unsigned player_hp{}, enemy_hp{}, cooldown_ticks{}, width{}, height{};
    bool paused{}, focused{}, visible{}, software_adapter{}, debug_layer{};
    std::uint64_t validation_errors{};
    char phase[32]{}, player_id[37]{}, enemy_id[37]{}, adapter[512]{};
    std::array<double, 3> player_position{}, enemy_position{};
    char camera[64]{};
    unsigned damage{}, active_switches{};
    bool combat_enabled{}, navigation_enabled{};
    std::uint32_t frozen{};
    char freeze_error[192]{};
    Checkpoint checkpoint;
    Capture capture;
};

// Never wait for the other process. A missed publication is retried on the next UI/render frame.
template<class T>
struct Slot {
    static_assert(std::is_trivially_copyable_v<T>);
    volatile LONG busy{};
    T value{};

    void write(const T& next)
    {
        if (InterlockedCompareExchange(&busy, 1, 0)) return;
        value = next;
        InterlockedExchange(&busy, 0);
    }

    void read(T& current)
    {
        if (InterlockedCompareExchange(&busy, 1, 0)) return;
        current = value;
        InterlockedExchange(&busy, 0);
    }
};

struct Channel {
    static constexpr std::uint32_t protocol = 0x4D535003;
    std::uint32_t version{protocol};
    HWND parent{};
    DWORD editor_pid{};
    std::uint64_t revision{};
    Checkpoint restore;
    volatile LONG stop{};
    Slot<View> request;
    Slot<Frame> response;

    // Only one request can be in flight. Frame.capture.id publishes the completed bytes.
    static constexpr unsigned max_width = 1280, max_height = 720;
    std::byte bmp[sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER) + max_width * max_height * 4];
};

class Mapping {
public:
    Mapping(HWND parent, std::uint64_t revision)
    {
        SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
        map(CreateFileMappingW(INVALID_HANDLE_VALUE, &security, PAGE_READWRITE, 0, sizeof(Channel), nullptr));
        ::new (channel_) Channel;
        channel_->parent = parent;
        channel_->editor_pid = GetCurrentProcessId();
        channel_->revision = revision;
    }

    explicit Mapping(HANDLE inherited)
    {
        DWORD flags{};
        if (!GetHandleInformation(inherited, &flags) || !(flags & HANDLE_FLAG_INHERIT) ||
            !SetHandleInformation(inherited, HANDLE_FLAG_INHERIT, 0)) {
            throw std::runtime_error("Expected an inherited play channel");
        }
        map(inherited);
    }

    Mapping(const Mapping&) = delete;
    Mapping& operator=(const Mapping&) = delete;
    ~Mapping()
    {
        UnmapViewOfFile(channel_);
        CloseHandle(handle_);
    }
    HANDLE handle() const { return handle_; }
    Channel* operator->() const { return channel_; }

private:
    void map(HANDLE mapping)
    {
        channel_ = mapping ? static_cast<Channel*>(MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, sizeof(Channel))) : nullptr;
        if (!channel_) {
            if (mapping) CloseHandle(mapping);
            throw std::runtime_error("Cannot map play channel");
        }
        handle_ = mapping;
    }
    HANDLE handle_{};
    Channel* channel_{};
};

}
