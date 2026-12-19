#include "apps/studio/play_session.hpp"

#include "apps/player/studio_link.hpp"
#include "engine/commands/launch.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <fstream>
#include <functional>
#include <thread>

namespace maha::studio {
namespace {

using Clock = std::chrono::steady_clock;
using modules::Json;
using Launch = std::function<Json(const commands::StudioRun&)>;

template<std::size_t N>
std::string text(const char (&source)[N])
{
    return {source, std::find(source, source + N, '\0')};
}

std::string player_diagnostic(const modules::ValidationError& failure)
{
    std::string message = failure.code + ": " + failure.what();
    if (failure.code == "E_PROCESS" && !failure.location.empty()) {
        const auto path = std::filesystem::u8path(failure.location);
        if (path.filename().native().starts_with(L"run-") && path.extension() == L".log") {
            // Only read the bounded first line of the launcher's own per-run stderr file on the worker.
            std::ifstream input(path, std::ios::binary);
            char line[1024]{};
            if (input.getline(line, sizeof(line)) && line[0] &&
                MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, line, -1, nullptr, 0)) {
                message += " / " + std::string(line);
            }
        }
    }
    if (!failure.location.empty()) message += " (" + failure.location + ")";
    return message;
}

bool same_state(const detail::Checkpoint& source, const detail::Checkpoint& candidate)
{
    const auto equal = [](const kernel::Vec3& a, const kernel::Vec3& b) {
        return a.x == b.x && a.y == b.y && a.z == b.z;
    };
    if (source.version != detail::Checkpoint::schema || candidate.version != source.version ||
        source.scene_hash != candidate.scene_hash || source.script != candidate.script ||
        source.tick != candidate.tick || source.enemy_state != candidate.enemy_state ||
        source.player != candidate.player || source.enemy != candidate.enemy ||
        !equal(source.player_position, candidate.player_position) || !equal(source.enemy_position, candidate.enemy_position) ||
        !equal(source.dash_velocity, candidate.dash_velocity) || source.dash_remaining != candidate.dash_remaining ||
        source.dash_ticks != candidate.dash_ticks || source.yaw != candidate.yaw || source.pitch != candidate.pitch ||
        source.zoom != candidate.zoom || source.combat.version != candidate.combat.version ||
        source.combat.tick != candidate.combat.tick || source.combat.last_attack != candidate.combat.last_attack) return false;
    for (std::size_t i = 0; i < source.fighters.size(); ++i) {
        const auto& old = source.fighters[i];
        const auto& next = candidate.fighters[i];
        if (old.entity != next.entity || old.health != next.health ||
            old.cooldown_until != next.cooldown_until || old.immune_until != next.immune_until ||
            old.attack_id != next.attack_id || old.attack_start != next.attack_start ||
            !equal(old.direction, next.direction) || old.hit != next.hit) return false;
    }
    return true;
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

    Session(HWND parent, std::uint64_t revision, Launch launch, detail::View initial,
            const detail::Checkpoint* checkpoint = nullptr)
        : channel(parent, revision), view(initial)
    {
        if (checkpoint) channel->restore = *checkpoint;
        channel->request.write(view);
        worker = std::jthread([this, launch = std::move(launch), revision](std::stop_token stop) {
            try {
                const commands::StudioRun studio{channel.handle(), revision, stop};
                output = launch(studio);
            } catch (const modules::ValidationError& failure) {
                worker_error = player_diagnostic(failure);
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

struct PlaySession::Reload {
    std::string phase{"freezing"};
    std::string error;
    bool was_paused{};
    DWORD source_pid{}, target_pid{};
    std::uint64_t revision{}, tick{};
    Clock::time_point started{Clock::now()};
    Launch launch;
    std::unique_ptr<Session> candidate;
};

PlaySession::PlaySession() = default;
PlaySession::~PlaySession() { stop(); }

void PlaySession::start(void* parent, const std::filesystem::path& project, const modules::Catalog& catalog,
                        std::uint64_t revision)
{
    if (active() || reloading()) throw std::logic_error("Play session is already active");
    const auto window = static_cast<HWND>(parent);
    DWORD pid{};
    if (!window || GetWindowThreadProcessId(window, &pid) != GetCurrentThreadId() || pid != GetCurrentProcessId()) {
        throw std::invalid_argument("Play requires a window owned by the Studio UI thread");
    }
    reload_.reset();
    session_ = std::make_unique<Session>(window, revision, [project, catalog](const commands::StudioRun& studio) {
        return commands::run_player(project, catalog, {.studio = &studio});
    }, detail::View{.focus = 1});
}

void PlaySession::update(int x, int y, int width, int height)
{
    if (active()) session_->poll(x, y, width, height);
    if (reloading()) update_reload(x, y, width, height);
    std::erase_if(retiring_, [](const auto& old) { return old->done.load(std::memory_order_acquire); });
}

void PlaySession::pause(bool paused)
{
    if (active() && !session_->stopping && !reloading()) session_->view.pause = paused;
}

void PlaySession::step()
{
    if (paused() && session_->view.pause && !reloading()) ++session_->view.steps;
}

void PlaySession::focus()
{
    if (active() && !session_->stopping) ++session_->view.focus;
}

void PlaySession::begin_reload(const std::filesystem::path& root, const Json& candidate,
                               const Json& lock, const Json& receipt)
{
    if (!active() || session_->stopping || !session_->frame.tick || reloading()) {
        throw std::logic_error("Reload requires a running or paused Game");
    }
    retiring_.reserve(retiring_.size() + 1);
    auto reload = std::make_unique<Reload>();
    reload->was_paused = session_->view.pause;
    reload->source_pid = session_->frame.pid;
    reload->revision = receipt.at("revision").get<std::uint64_t>();
    reload->launch = [root, candidate, lock, receipt](const commands::StudioRun& studio) {
        return commands::run_prepared(root, candidate, lock, receipt, studio);
    };
    reload_ = std::move(reload);
    ++reload_serial_;
    if (!reload_serial_) ++reload_serial_;
    session_->view.pause = true;
    session_->view.freeze = reload_serial_;
}

bool PlaySession::reloading() const
{
    return reload_ && (reload_->phase == "freezing" || reload_->phase == "preparing" || reload_ready());
}

bool PlaySession::reload_ready() const { return reload_ && reload_->phase == "ready"; }

void PlaySession::update_reload(int x, int y, int width, int height)
{
    auto& reload = *reload_;
    if (!reload_ready() && (!active() || session_->stopping)) return reject_reload("Source Player closed");
    if (!reload_ready() && Clock::now() - reload.started > std::chrono::seconds(30)) {
        return reject_reload("Player did not restore and render in time");
    }
    const auto& source = session_->frame;
    if (!reload.candidate) {
        if (source.frozen != reload_serial_) return;
        if (source.freeze_error[0]) return reject_reload(text(source.freeze_error));
        if (!source.paused || !source.tick || source.checkpoint.tick != source.tick ||
            source.checkpoint.version != detail::Checkpoint::schema) return reject_reload("Invalid source checkpoint");
        reload.tick = source.tick;
        const detail::View stage{.width = static_cast<int>(source.width), .height = static_cast<int>(source.height),
            .pause = true, .staging = true, .freeze = reload_serial_};
        try {
            reload.candidate = std::make_unique<Session>(session_->channel->parent, reload.revision,
                std::move(reload.launch), stage, &source.checkpoint);
        } catch (const std::exception& error) {
            return reject_reload(error.what());
        }
        reload.phase = "preparing";
    }
    auto& next = *reload.candidate;
    next.poll(x, y, width > 0 ? width : static_cast<int>(source.width),
        height > 0 ? height : static_cast<int>(source.height));
    if (next.finished || next.stopping) return reject_reload(next.error.empty() ? "Candidate Player exited" : next.error);
    const auto& frame = next.frame;
    if (frame.frozen != reload_serial_) return;
    if (frame.freeze_error[0]) return reject_reload(text(frame.freeze_error));
    if (!frame.paused || frame.tick != reload.tick || !frame.submitted_frames || frame.validation_errors ||
        frame.visible || frame.focused || !frame.pid || frame.pid == reload.source_pid ||
        !same_state(source.checkpoint, frame.checkpoint)) {
        return reject_reload("Candidate did not preserve the declared state in its first DX12 frame");
    }
    reload.target_pid = frame.pid;
    reload.phase = "ready";
}

void PlaySession::retire(std::unique_ptr<Session> session)
{
    if (!session || session->finished) return;
    session->stop();
    retiring_.push_back(std::move(session));
}

void PlaySession::commit_reload()
{
    if (!reload_ready() || reload_->candidate->done.load(std::memory_order_acquire)) {
        throw std::logic_error("No verified Game to activate");
    }
    auto previous = std::move(session_);
    session_ = std::move(reload_->candidate);
    session_->view.freeze = 0;
    session_->view.staging = false;
    session_->view.pause = reload_->was_paused;
    session_->view.x = previous->view.x;
    session_->view.y = previous->view.y;
    session_->view.width = previous->view.width;
    session_->view.height = previous->view.height;
    if (previous->frame.focused) ++session_->view.focus;
    session_->channel->request.write(session_->view);
    reload_->phase = "applied";
    retire(std::move(previous));
}

void PlaySession::reject_reload(std::string error)
{
    retire(std::move(reload_->candidate));
    reload_->launch = {};
    reload_->phase = error.empty() ? "cancelled" : "error";
    reload_->error = std::move(error);
    session_->view.freeze = 0;
    session_->view.pause = reload_->was_paused;
    session_->channel->request.write(session_->view);
}

void PlaySession::cancel_reload()
{
    if (reloading()) reject_reload({});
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
    cancel_reload();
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
        {"camera", text(frame.camera)}, {"damage", frame.damage},
        {"gpu", {{"adapter", text(frame.adapter)}, {"submitted_frames", frame.submitted_frames},
                 {"software_adapter", frame.software_adapter}, {"resizes", frame.resizes},
                 {"debug_layer", frame.debug_layer}, {"errors", frame.validation_errors}}},
        {"capture", {{"id", capture.id}, {"tick", capture.tick}, {"width", capture.width}, {"height", capture.height},
                     {"error", text(capture.error)}, {"requested", session_ ? session_->view.capture : 0}}},
        {"error", session_ ? session_->error : ""}};
    state["reload"] = {{"phase", reload_ ? reload_->phase : "idle"}, {"error", reload_ ? reload_->error : ""},
        {"source_pid", reload_ ? reload_->source_pid : 0}, {"target_pid", reload_ ? reload_->target_pid : 0},
        {"tick", reload_ ? reload_->tick : 0}, {"revision", reload_ ? reload_->revision : 0},
        {"schema_version", detail::Checkpoint::schema}, {"retiring", retiring_.size()}};
    if (reload_ && frame.frozen == reload_serial_ && frame.checkpoint.version) {
        const auto& saved = frame.checkpoint;
        state["reload"]["checkpoint"] = {
            {"tick", saved.tick}, {"round_tick", saved.script.tick}, {"combat_tick", saved.combat.tick},
            {"heartbeat_remaining", saved.script.heartbeat_remaining}, {"enemy_active_until", saved.script.active_until},
            {"last_attack", saved.combat.last_attack}, {"dash_remaining", saved.dash_remaining}};
    }
    if (session_ && session_->finished && session_->output.is_object()) {
        const auto& output = session_->output;
        if (output.contains("gpu")) state["gpu"].update(output.at("gpu"));
        if (output.contains("render_style")) state["render_style"] = output.at("render_style");
        state["run_log"] = output.value("run_log", "");
        state["run_diagnostics"] = output.value("run_diagnostics", "");
    }
    return state;
}

}
