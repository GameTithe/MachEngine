#include "bridge.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <sddl.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <deque>
#include <format>
#include <mutex>
#include <thread>
#include <utility>

namespace maha::studio {
namespace {
using namespace std::chrono_literals;

struct Handle {
    HANDLE h{};
    explicit Handle(HANDLE value = nullptr) : h(value) {}
    ~Handle() { close(); }
    Handle(const Handle&) = delete;
    Handle(Handle&& other) noexcept : h(std::exchange(other.h, nullptr)) {}
    void close()
    {
        if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h);
        h = nullptr;
    }
};

void check(BOOL success)
{
    if (!success) throw std::runtime_error(std::format("Win32 error {}", GetLastError()));
}

struct LocalSecurity {
    SECURITY_ATTRIBUTES attrs{sizeof(SECURITY_ATTRIBUTES)};
    LocalSecurity()
    {
        Handle token;
        check(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token.h));
        DWORD length{};
        GetTokenInformation(token.h, TokenUser, nullptr, 0, &length);
        std::vector<std::byte> bytes(length);
        check(GetTokenInformation(token.h, TokenUser, bytes.data(), length, &length));
        LPWSTR sid{};
        check(ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(bytes.data())->User.Sid, &sid));
        const auto acl = std::wstring(L"D:P(A;;GA;;;") + sid + L")";
        LocalFree(sid);
        check(ConvertStringSecurityDescriptorToSecurityDescriptorW(
            acl.c_str(), SDDL_REVISION_1, &attrs.lpSecurityDescriptor, nullptr));
    }
    ~LocalSecurity() { LocalFree(attrs.lpSecurityDescriptor); }
};

bool complete(HANDLE pipe, OVERLAPPED& op, BOOL completed, DWORD& bytes, std::stop_token stop, bool connecting = false)
{
    if (!completed) {
        const auto code = GetLastError();
        if (code == ERROR_PIPE_CONNECTED && connecting) return true;
        if (code != ERROR_IO_PENDING) return false;
        const auto until = GetTickCount64() + 5000;
        while (WaitForSingleObject(op.hEvent, 50) == WAIT_TIMEOUT) {
            if (!stop.stop_requested() && (connecting || GetTickCount64() < until)) continue;
            CancelIoEx(pipe, &op);
            GetOverlappedResult(pipe, &op, &bytes, TRUE);
            return false;
        }
    }
    return GetOverlappedResult(pipe, &op, &bytes, FALSE) != 0;
}

Json decode(const std::string& line)
{
    return Json::parse(line, [](int depth, Json::parse_event_t, Json&) {
        if (depth > 24) throw std::runtime_error("Request too deep");
        return true;
    });
}
}

Json error_reply(std::string code, std::string message)
{
    return {{"ok", false}, {"error", {{"code", std::move(code)}, {"message", std::move(message)}}}};
}

struct Bridge::Service {
    std::mutex mutex;
    std::deque<std::shared_ptr<Query>> queue;
    std::vector<std::jthread> workers;

    Json handle(const std::string& line, std::stop_token stop)
    {
        auto query = std::make_shared<Query>();
        query->message = decode(line);
        auto result = query->answer.get_future();
        {
            std::scoped_lock lock(mutex);
            if (queue.size() >= 8) return error_reply("E_BUSY", "Studio is busy");
            queue.push_back(query);
        }
        const auto until = GetTickCount64() + 12000;
        while (!stop.stop_requested() && GetTickCount64() < until) {
            if (result.wait_for(20ms) == std::future_status::ready) return result.get();
        }
        query->expired = true;
        return error_reply("E_TIMEOUT", "Studio did not respond");
    }

    void serve(HANDLE pipe, HANDLE event, std::stop_token stop)
    {
        while (!stop.stop_requested()) {
            OVERLAPPED op{};
            op.hEvent = event;
            ResetEvent(event);
            DWORD bytes{};
            if (!complete(pipe, op, ConnectNamedPipe(pipe, &op), bytes, stop, true)) {
                DisconnectNamedPipe(pipe);
                continue;
            }
            std::string line;
            std::array<char, 4096> chunk;
            const auto deadline = GetTickCount64() + 5000;
            while (line.size() < 65536 && GetTickCount64() < deadline && !stop.stop_requested()) {
                ResetEvent(event);
                if (!complete(pipe, op, ReadFile(pipe, chunk.data(), DWORD(chunk.size()), nullptr, &op), bytes, stop)
                    || !bytes) break;
                line.append(chunk.data(), bytes);
                if (line.find('\n') != std::string::npos) break;
            }
            std::string reply;
            try {
                if (line.empty() || line.size() > 65536 || line.find('\n') != line.size() - 1)
                    throw std::runtime_error("Invalid framing");
                reply = handle(line, stop).dump(-1, ' ', false, Json::error_handler_t::replace);
                if (reply.size() >= 32 * 1024 * 1024) reply = error_reply("E_SIZE", "Reply too large").dump();
            } catch (...) {
                reply = error_reply("E_ARGUMENT", "Expected a single UTF-8 JSON request").dump();
            }
            reply += '\n';
            ResetEvent(event);
            if (complete(pipe, op, WriteFile(pipe, reply.data(), DWORD(reply.size()), nullptr, &op), bytes, stop)) {
                // The client closes after consuming LF. Avoid an unbounded FlushFileBuffers on an abandoned pipe.
                const auto until = GetTickCount64() + 5000;
                while (!stop.stop_requested() && GetTickCount64() < until &&
                    PeekNamedPipe(pipe, nullptr, 0, nullptr, &bytes, nullptr)) std::this_thread::sleep_for(2ms);
            }
            DisconnectNamedPipe(pipe);
        }
    }
};

Bridge::Bridge(const std::string& id) : service_(std::make_unique<Service>())
{
    if (id.empty() || id.size() > 96 ||
        id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-") != std::string::npos)
        throw std::invalid_argument("Invalid Studio pipe id");
    LocalSecurity security;
    const auto name = LR"(\\.\pipe\MachStudio-)" + std::wstring(id.begin(), id.end());
    for (int i = 0; i < 4; ++i) {
        Handle pipe(CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED |
            (i == 0 ? FILE_FLAG_FIRST_PIPE_INSTANCE : 0), PIPE_TYPE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
            4, 64 * 1024, 64 * 1024, 5000, &security.attrs));
        check(pipe.h != INVALID_HANDLE_VALUE);
        Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        check(event.h != nullptr);
        service_->workers.emplace_back([service = service_.get(), p = std::move(pipe), e = std::move(event)]
            (std::stop_token stop) { service->serve(p.h, e.h, stop); });
    }
}

Bridge::~Bridge()
{
    for (auto& worker : service_->workers) worker.request_stop();
}

std::shared_ptr<Query> Bridge::next()
{
    std::scoped_lock lock(service_->mutex);
    while (!service_->queue.empty()) {
        auto query = std::move(service_->queue.front());
        service_->queue.pop_front();
        if (!query->expired) return query;
    }
    return {};
}

}
