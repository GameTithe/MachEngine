#include "apps/studio/play_session.hpp"

#include "apps/player/studio_link.hpp"
#include "engine/commands/launch.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>

namespace maha::studio {
namespace {

using Clock = std::chrono::steady_clock;
using modules::Json;

template<std::size_t N>
std::string text(const char (&source)[N])
{
    return {source, std::find(source, source + N, '\0')};
}

}

struct PlaySession::Session {
    detail::Mapping channel;
    detail::View view;
    detail::Frame frame;
    Clock::time_point started{Clock::now()};
    bool stopping{}, finished{};
    std::string error;
    Json output;
    std::string worker_error;
    std::atomic_bool done{};
    // Destroy this first. The worker reads the channel and writes its result until it exits.
    std::jthread worker;

    Session(HWND parent, const std::filesystem::path& project, const modules::Catalog& catalog, std::uint64_t revision)
        : channel(parent, revision)
    {
        view.focus = 1;
        worker = std::jthread([this, project, catalog, revision](std::stop_token stop) {
            try {
                const commands::StudioRun studio{channel.handle(), revision, stop};
                output = commands::run_player(project, catalog, {.studio = &studio});
            } catch (const modules::ValidationError& failure) {
                worker_error = failure.code + ": " + failure.what();
                if (!failure.location.empty()) worker_error += " (" + failure.location + ")";
            } catch (const std::exception& failure) {
                worker_error = failure.what();
            }
            done.store(true, std::memory_order_release);
        });
    }

    void poll(int x, int y, int width, int height)
    {
        view.x = x;
        view.y = y;
        view.width = std::max(width, 0);
        view.height = std::max(height, 0);
        channel->request.write(view);
        channel->response.read(frame);
        if (done.load(std::memory_order_acquire)) {
            worker.join();
            channel->response.read(frame);
            finished = true;
            if (error.empty()) error = worker_error;
            if (!stopping && error.empty() && !frame.pid) error = "Player exited before connecting to Studio";
            if (GetForegroundWindow() == channel->parent && !GetFocus()) SetFocus(channel->parent);
        } else if (!frame.pid && !stopping && Clock::now() - started > std::chrono::seconds(60)) {
            error = "Player startup timed out";
            stop();
        }
    }

    void stop()
    {
        if (finished || stopping) return;
        stopping = true;
        InterlockedExchange(&channel->stop, 1);
        worker.request_stop();
    }
};

PlaySession::PlaySession() = default;
PlaySession::~PlaySession() { stop(); }

void PlaySession::start(void* parent, const std::filesystem::path& project, const modules::Catalog& catalog,
                        std::uint64_t revision)
{
    if (active()) throw std::logic_error("Play session is already active");
    const auto window = static_cast<HWND>(parent);
    DWORD pid{};
    if (!window || GetWindowThreadProcessId(window, &pid) != GetCurrentThreadId() || pid != GetCurrentProcessId()) {
        throw std::invalid_argument("Play requires a window owned by the Studio UI thread");
    }
    session_ = std::make_unique<Session>(window, project, catalog, revision);
}

void PlaySession::update(int x, int y, int width, int height)
{
    if (active()) session_->poll(x, y, width, height);
}

void PlaySession::pause(bool paused)
{
    if (active() && !session_->stopping) session_->view.pause = paused;
}

void PlaySession::step()
{
    if (paused() && session_->view.pause) ++session_->view.steps;
}

void PlaySession::focus()
{
    if (active() && !session_->stopping) ++session_->view.focus;
}

std::uint32_t PlaySession::request_capture()
{
    if (!active() || session_->stopping || !session_->frame.visible ||
        session_->view.capture != session_->frame.capture.id) return 0;
    ++capture_serial_;
    if (!capture_serial_) ++capture_serial_;
    return session_->view.capture = capture_serial_;
}

std::vector<std::byte> PlaySession::capture_bmp(std::uint32_t id) const
{
    if (!id || !session_ || session_->view.capture != id) return {};
    const auto& capture = session_->frame.capture;
    const auto* bmp = session_->channel->bmp;
    if (capture.id != id || capture.error[0] || !capture.bytes || capture.bytes > sizeof(session_->channel->bmp)) return {};
    return {bmp, bmp + capture.bytes};
}

void PlaySession::stop()
{
    if (session_) session_->stop();
}

bool PlaySession::active() const { return session_ && !session_->finished; }
bool PlaySession::paused() const { return active() && !session_->stopping && session_->frame.paused; }

Json PlaySession::state() const
{
    const detail::Frame empty;
    const auto& frame = session_ ? session_->frame : empty;
    const auto& capture = frame.capture;
    const auto mode = !active() ? (session_ && !session_->error.empty() ? "error" : "stopped")
        : session_->stopping ? "stopping" : !frame.pid ? "starting" : frame.paused ? "paused" : "playing";
    Json state{{"mode", mode}, {"active", active()}, {"paused", paused()}, {"focused", active() && frame.focused},
        {"visible", active() && frame.visible}, {"pid", frame.pid}, {"width", frame.width}, {"height", frame.height},
        {"tick", frame.tick}, {"round_tick", frame.round_tick}, {"world_epoch", frame.world_epoch},
        {"player_id", text(frame.player_id)}, {"enemy_id", text(frame.enemy_id)},
        {"player_position", frame.player_position}, {"enemy_position", frame.enemy_position},
        {"player_hp", frame.player_hp}, {"enemy_hp", frame.enemy_hp}, {"phase", text(frame.phase)},
        {"cooldown_ticks", frame.cooldown_ticks}, {"revision", session_ ? session_->channel->revision : 0},
        {"gpu", {{"adapter", text(frame.adapter)}, {"submitted_frames", frame.submitted_frames},
                 {"software_adapter", frame.software_adapter}, {"resizes", frame.resizes},
                 {"debug_layer", frame.debug_layer}, {"errors", frame.validation_errors}}},
        {"capture", {{"id", capture.id}, {"tick", capture.tick}, {"width", capture.width}, {"height", capture.height},
                     {"error", text(capture.error)}, {"requested", session_ ? session_->view.capture : 0}}},
        {"error", session_ ? session_->error : ""}};
    if (session_ && session_->finished && session_->output.is_object()) {
        const auto& output = session_->output;
        if (output.contains("gpu")) state["gpu"].update(output.at("gpu"));
        state["run_log"] = output.value("run_log", "");
        state["run_diagnostics"] = output.value("run_diagnostics", "");
    }
    return state;
}

}
