#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "asset_client.hpp"
#include "asset_process.hpp"
#include "engine/kernel/kernel.hpp"
#include "engine/modules/resolver.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <fstream>
#include <future>
#include <unordered_map>
#include <string_view>

namespace maha::studio {
namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

void check(bool value)
{
    if (!value) throw modules::ValidationError("E_ARGUMENT", "", "에셋 명령의 형식과 입력값을 확인하세요.");
}

Json read_file(const fs::path& path, std::uintmax_t limit)
{
    if (fs::file_size(path) > limit) throw std::runtime_error("에셋 목록 크기 제한을 초과했습니다.");
    std::ifstream stream(path, std::ios::binary);
    if (!stream) throw std::runtime_error("에셋 목록을 읽을 수 없습니다.");
    return Json::parse(stream);
}

void relative_path(const Json& entry)
{
    const auto& name = entry.get_ref<const std::string&>();
    if (name.empty()) return;
    const auto path = fs::u8path(name);
    if (name.find('\0') != name.npos || name.find(':') != name.npos || path.has_root_path() ||
        std::ranges::find(path, fs::path("..")) != path.end())
        throw std::runtime_error("프로젝트 내부의 에셋 경로만 사용할 수 있습니다.");
}

void check_paths(const Json& entry)
{
    for (const auto* key : {"model","thumbnail","concept","sheet","image","preview","style_preview"})
        if (entry.contains(key)) relative_path(entry.at(key));
    if (entry.contains("images")) for (const auto& item : entry.at("images")) relative_path(item);
    if (entry.contains("style") && entry.at("style").contains("images"))
        for (const auto& path : entry.at("style").at("images")) relative_path(path);
    if (entry.contains("quality") && entry.at("quality").is_object()) {
        const auto& report = entry.at("quality");
        if (report.contains("renders")) for (const auto& path : report.at("renders")) relative_path(path);
        if (report.contains("history"))
            for (const auto& row : report.at("history"))
                for (const auto& path : row.at("renders")) relative_path(path);
    }
}

Json read_library(const fs::path& file, const std::string& id)
{
    auto value = read_file(file, 128ull << 20);
    check_paths(value);
    if (value.at("schema_version") != 1 || value.at("project_id") != id ||
        !value.at("revision").is_number_unsigned() || !value.at("active_style").is_string() ||
        !value.at("running").is_boolean() || !value.at("paused").is_boolean())
        throw std::runtime_error("에셋 목록의 프로젝트 또는 버전이 맞지 않습니다.");
    for (auto key : {"assets","queue","styles","categories"}) {
        if (!value.at(key).is_array()) throw std::runtime_error("잘못된 에셋 목록입니다.");
        for (const auto& row : value.at(key)) {
            if (!row.at("id").is_string()) throw std::runtime_error("에셋 ID를 확인하세요.");
            check_paths(row);
            if (row.contains("artifacts")) {
                const auto& art = row.at("artifacts");
                if (!art.is_array()) throw std::runtime_error("생성 이미지 목록을 확인하세요.");
                for (const auto& item : art) relative_path(item.at("image"));
            }
            if (key == std::string_view("assets")) {
                if (!row.at("versions").is_array()) throw std::runtime_error("에셋 버전 목록을 확인하세요.");
                for (const auto& version : row.at("versions")) check_paths(version);
            }
        }
    }
    return value;
}

std::string folded(std::string value)
{
    for (auto& c : value) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return value;
}

struct Process final {
    HANDLE handle{};
    fs::path folder;
    std::string id;
    bool accepted{}, starts_jobs{}, recovery{};

    bool can_cleanup() const
    {
        if (!handle || WaitForSingleObject(handle, 0) == WAIT_OBJECT_0) return true;
        // Detach without cancelling an export or removing an unread request.
        // Recheck the final receipt in case the worker already checked the marker.
        std::ofstream(folder / L"detached", std::ios::binary).close();
        if (WaitForSingleObject(handle, 0) == WAIT_OBJECT_0) return true;
        std::error_code ec;
        const auto reply = folder / L"reply.json";
        return fs::is_regular_file(reply, ec) && read_file(reply, 2ull << 20).value("final", false);
    }

    ~Process()
    {
        try {
            if (!folder.empty() && can_cleanup()) {
                std::error_code ignored;
                fs::remove(folder / L"request.json", ignored);
                fs::remove(folder / L"reply.json", ignored);
                fs::remove(folder / L"detached", ignored);
                fs::remove(folder, ignored);
            }
        } catch (const std::exception&) {
            // A detached worker may have already removed the receipt.
        }
        if (handle) CloseHandle(handle);
    }
};
}

struct AssetClient::Data {
    fs::path project, file;
    std::string project_id;
    Json snapshot{{"revision",0},{"assets",Json::array()},{"queue",Json::array()},
                  {"styles",Json::array()},{"categories",Json::array()},{"running",false},
                  {"paused",false},{"active_style","toon"},{"message",""},{"error",""}};
    Json last = Json::object();
    std::uint64_t waiting_revision{};
    bool opened{}, needs_recovery{};
    std::vector<std::unique_ptr<Process>> processes;
    Clock::time_point next{};
    fs::file_time_type stamp{};
    std::future<Json> read;
    std::string error;
};

AssetClient::AssetClient() : data_(std::make_unique<Data>()) {}
AssetClient::~AssetClient() = default;

void AssetClient::reset(const fs::path& root, std::string id)
{
    data_ = std::make_unique<Data>();
    data_->project = root;
    data_->project_id = std::move(id);
    data_->file = root / L".maha/studio/library.json";
}

const Json& AssetClient::snapshot() const { return data_->snapshot; }

bool AssetClient::pending() const
{
    return data_->waiting_revision > data_->snapshot.at("revision").get<std::uint64_t>() ||
           std::ranges::any_of(data_->processes, [](const auto& proc) { return !proc->accepted; });
}

void AssetClient::invalidate() { data_->opened = false; }

bool AssetClient::reconcile(const Json& records)
{
    // Only the engine has the current importer fingerprint. Never persist this
    // view over the worker's immutable audit or map an old version to a new key.
    bool refresh = false;
    std::unordered_map<std::string, const Json*> by_id;
    for (const auto& record : records) by_id.emplace(record.at("asset_id").get<std::string>(), &record);
    for (auto& asset : data_->snapshot.at("assets")) {
        for (auto& version : asset.at("versions")) {
            if (!version.is_object() || !version.contains("asset_id") || !version.at("asset_id").is_string()) continue;
            const auto& id = version.at("asset_id").get_ref<const std::string&>();
            if (id.empty()) continue;
            const auto match = by_id.find(id);
            const auto* record = match == by_id.end() ? nullptr : match->second;
            const bool same = record && version.contains("key") && version.at("key") == record->at("key");
            const bool source_changed = version.contains("stale") && version.at("stale") == true;
            if (!same || (source_changed && !record->value("stale", false))) refresh = true;
            version["stale"] = !same || record->value("stale", false);
            version["reimport"] = same && record->value("stale", false);
        }
    }
    return refresh;
}

void AssetClient::open()
{
    auto& d = *data_;
    if (d.opened || d.project.empty() || pending()) return;
    d.opened = true;
    try { request({{"op","asset_studio"},{"action","sync"}}, false); }
    catch (const std::exception& e) { d.snapshot["error"] = d.error = e.what(); }
}

void AssetClient::validate(const Json& command)
{
    const auto action = command.at("action").get<std::string>();
    auto fields = [&](std::initializer_list<std::string_view> options) {
        for (const auto& [key, value] : command.items()) {
            if (key == "op" || key == "action") continue;
            if (key == "revision") check(value.is_number_unsigned());
            else check(std::ranges::find(options, key) != options.end());
        }
    };
    if (action == "navigate") fields({"tab","asset","version","detail","art_image","compare_version","expanded","search",
                                     "category","folder","favorites","sort"});
    else if (action == "preview") { fields({"options"}); check(command.at("options").is_object()); }
    else if (action == "enqueue") {
        fields({"items","start"});
        const auto& items = command.at("items");
        check(items.is_array() && !items.empty() && items.size() <= 100);
        for (const auto& item : items) check(item.is_object());
    } else if (action == "edit") fields({"asset","name","folder","tags","favorite"});
    else if (action == "retry") fields({"job","start"});
    else if (action == "remove") fields({"job"});
    else if (action == "select_style") fields({"style_id"});
    else if (action == "activate") fields({"asset","version"});
    else if (action == "validate") fields({"asset","version","repair","visual"});
    else if (action == "save_style") fields({"style","duplicate","activate"});
    else if (action == "preview_style") fields({"style","category","prompt"});
    else { check(action == "sync" || action == "run" || action == "pause"); fields({}); }
}

void AssetClient::request(const Json& command, bool from_picker)
{
    launch(command, from_picker, false);
}

void AssetClient::launch(const Json& command, bool from_picker, bool recovery)
{
    auto& d = *data_;
    validate(command);
    if (pending()) throw modules::ValidationError("E_BUSY", "", "이전 에셋 명령을 처리 중입니다.");
    d.opened = true;
    const auto python = character_python(environment(L"MAHA_CHARACTER_PYTHON"),
                                        environment(L"USERPROFILE"), environment(L"PATH"));
    const auto source = fs::u8path(MAHA_SOURCE_ROOT) / "tools/character";
    const auto script = source / "asset_worker.py";
    if (python.empty()) throw std::runtime_error("MachAI Python 또는 MAHA_CHARACTER_PYTHON 경로를 확인하세요.");
    if (!fs::is_regular_file(script)) throw std::runtime_error("tools/character/asset_worker.py가 없습니다.");
    std::array<wchar_t,32768> executable{};
    const auto length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    if (!length || length >= executable.size()) throw std::runtime_error("MachStudio 경로를 확인하세요.");
    const auto cook = fs::path(executable.data()).parent_path() / "assetcook.exe";
    if (!fs::is_regular_file(cook)) throw std::runtime_error("MachStudio와 assetcook을 함께 빌드하세요.");

    auto proc = std::make_unique<Process>();
    proc->id = kernel::Uuid::generate().str();
    const auto& action = command.at("action");
    proc->recovery = recovery;
    proc->starts_jobs = action == "run" || action == "validate" || action == "preview_style" ||
        ((action == "enqueue" || action == "retry") && command.value("start", false));
    const auto folder = fs::temp_directory_path() / ("MachAssets-" + proc->id);
    if (!fs::create_directory(folder)) throw std::runtime_error("에셋 작업 폴더 생성에 실패했습니다.");
    proc->folder = folder;
    const auto request = folder / L"request.json";
    {
        std::ofstream file(request, std::ios::binary);
        file.exceptions(std::ios::badbit | std::ios::failbit);
        // Pin the editor snapshot across process startup. The worker checks it
        // under lock before changing metadata or submitting a batch to ChatGPT.
        if ((action == "run" || action == "edit") && !command.contains("revision")) {
            auto guarded = command;
            guarded["revision"] = d.snapshot.at("revision");
            file << guarded.dump();
        } else {
            file << command.dump();
        }
        file.close();
    }
    // Pass user text only as UTF-8 JSON. Never splice it into a shell command.
    auto line = quote_argument(python.native()) + L" -E -s -X utf8 " + quote_argument(script.native())
        + L" --project " + quote_argument(d.project.native()) + L" --assetcook " + quote_argument(cook.native())
        + L" --studio-ipc --request " + quote_argument(request.native())
        + L" --response " + quote_argument((folder / L"reply.json").native());
    if (from_picker) line += L" --external-images";
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(python.c_str(), line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                        source.c_str(), &startup, &process))
        throw std::runtime_error("백그라운드 생성 프로세스를 시작할 수 없습니다.");
    CloseHandle(process.hThread);
    proc->handle = process.hProcess;
    if (!recovery) {
        d.error.clear();
        d.snapshot["error"] = "";
        d.last = {{"id",proc->id},{"action",action},{"status","pending"}};
    }
    d.processes.push_back(std::move(proc));
    d.next = {};
}

bool AssetClient::poll()
{
    auto& d = *data_;
    if (d.project.empty()) return false;
    bool changed{};
    if (d.read.valid() && d.read.wait_for(0s) == std::future_status::ready) {
        try {
            d.snapshot = d.read.get();
            if (!d.error.empty()) d.snapshot["error"] = d.error;
        } catch (const std::exception&) {
            d.waiting_revision = 0;
            d.snapshot["error"] = "에셋 라이브러리를 읽지 못했습니다. 파일과 프로젝트 ID를 확인하세요.";
        }
        changed = true;
    }
    if (Clock::now() < d.next && (!d.needs_recovery || pending())) return changed;
    d.next = Clock::now() + (pending() ? 80ms : 350ms);
    std::error_code ec;
    std::erase_if(d.processes, [&](auto& ptr) {
        auto& proc = *ptr;
        const bool done = WaitForSingleObject(proc.handle, 0) != WAIT_TIMEOUT;
        const auto response = proc.folder / L"reply.json";
        if ((!proc.accepted || done) && (done || fs::is_regular_file(response, ec))) {
            const bool latest = !proc.recovery && d.last.at("id") == proc.id;
            bool terminal_error{};
            try {
                const auto reply = read_file(response, 2ull << 20);
                const bool final = reply.at("final").get<bool>();
                // An ACK remains on disk until the final receipt replaces it.
                // Only consume a final receipt after checking process termination.
                if (final && !done) return false;
                if (done && !final) throw std::runtime_error("최종 작업 결과를 받지 못했습니다.");
                if (!reply.at("ok").get<bool>()) {
                    terminal_error = final;
                    throw std::runtime_error(reply.at("error").get<std::string>());
                }
                const auto& result = reply.at("result");
                const auto revision = result.at("revision").get<std::uint64_t>();
                if (done) {
                    DWORD exit_code{};
                    if (!GetExitCodeProcess(proc.handle, &exit_code))
                        throw std::runtime_error("작업 종료 상태를 확인할 수 없습니다.");
                    if (proc.starts_jobs && (!result.at("completed").is_number_unsigned() ||
                                             !result.at("failed").is_number_unsigned()))
                        throw std::runtime_error("완료 및 실패 건수를 확인할 수 없습니다.");
                    // Mixed batches intentionally exit 1 with a valid receipt.
                    const DWORD expected = proc.starts_jobs && result.at("failed") != 0 ? 1 : 0;
                    if (exit_code != expected) throw std::runtime_error("작업 프로세스가 비정상 종료되었습니다.");
                }
                if (latest) {
                    d.last["status"] = done ? "finished" : "accepted";
                    d.last["result"] = result;
                }
                if (latest || proc.recovery) {
                    d.waiting_revision = revision;
                    if (proc.recovery || (done && proc.starts_jobs) ||
                        revision > d.snapshot.at("revision").get<std::uint64_t>()) d.stamp = {};
                }
            } catch (const std::exception& e) {
                if (!done) return false;
                const bool interrupted = proc.starts_jobs && (!terminal_error || proc.accepted);
                if (interrupted) d.needs_recovery = true;
                if (latest || interrupted || proc.recovery) {
                    if (proc.recovery) d.error = "대기열 자동 복구에 실패했습니다. 라이브러리를 새로고침하세요.";
                    else if (interrupted) d.error = "생성 작업이 중단되었습니다. 대기열을 확인한 후 직접 재개하세요.";
                    else d.error = fs::is_regular_file(response, ec)
                        ? e.what() : "Python 작업이 종료되었습니다. MachAI 환경과 필수 패키지를 확인하세요.";
                    d.snapshot["error"] = d.error;
                }
                if (latest) {
                    d.waiting_revision = 0;
                    d.last["status"] = "failed";
                    d.last["error"] = d.error;
                }
            }
            proc.accepted = changed = true;
            fs::remove(proc.folder / L"request.json", ec);
        }
        return done;
    });
    if (d.needs_recovery && !pending()) {
        // The worker lock distinguishes an interrupted job from another live
        // editor. Sync only repairs queue state and never replays a user request.
        d.needs_recovery = false;
        try { launch({{"op","asset_studio"},{"action","sync"}}, false, true); }
        catch (const std::exception& e) { d.snapshot["error"] = d.error = e.what(); }
        changed = true;
    }
    if (!d.read.valid()) {
        const auto stamp = fs::last_write_time(d.file, ec);
        if (!ec && stamp != d.stamp) {
            d.stamp = stamp;
            d.read = std::async(std::launch::async, read_library, d.file, d.project_id);
        } else if (ec && (d.stamp != fs::file_time_type{} || d.waiting_revision)) {
            d.stamp = {};
            d.waiting_revision = 0;
            d.snapshot["error"] = "저장된 에셋 목록 파일을 찾을 수 없습니다.";
            changed = true;
        }
    }
    return changed;
}

Json AssetClient::state() const
{
    const auto& data = snapshot();
    Json result{{"assets",data.at("assets").size()},{"jobs",data.at("queue").size()},
                {"pending",pending()},{"request",data_->last}};
    for (auto key : {"revision","running","paused","active_style","message","error"})
        if (data.contains(key)) result[key] = data.at(key);
    return result;
}

Json AssetClient::query(const Json& args) const
{
    static constexpr std::string_view allowed[]{"op","asset","category","search","folder","favorites","offset","limit","job"};
    for (const auto& [key,_] : args.items()) check(std::ranges::find(allowed, key) != std::end(allowed));
    const auto& data = snapshot();
    auto result = state();
    const auto term = folded(args.value("search",""));
    const auto category = args.value("category","");
    const auto folder = args.value("folder","");
    const auto id = args.value("asset","");
    const auto job = args.value("job","");
    const auto limit = args.value("limit",25);
    const auto offset = args.value("offset",0);
    check(limit > 0 && limit <= 100 && offset >= 0);
    for (auto key : {"styles","categories","style_preview"}) if (data.contains(key)) result[key] = data.at(key);
    auto& list = result["assets"] = Json::array();
    auto& queue = result["queue"] = Json::array();
    std::size_t matches{}, jobs{};
    for (const auto& a : data.at("assets")) {
        if ((!id.empty() && a.at("id") != id) || (!category.empty() && a.at("category") != category) ||
            (!folder.empty() && a.at("folder") != folder && !a.value("folder","").starts_with(folder + "/")) ||
            (args.value("favorites",false) && a.at("favorite") != true))
            continue;
        if (!term.empty()) {
            auto haystack = a.value("name","") + " " + a.value("folder","") + " " + a.at("tags").dump();
            for (const auto& v : a.at("versions")) haystack += " " + v.value("prompt","") + " " + v.value("asset_id","");
            if (folded(haystack).find(term) == std::string::npos) continue;
        }
        if (matches++ >= static_cast<unsigned>(offset) && list.size() < static_cast<unsigned>(limit)) list.push_back(a);
    }
    for (const auto& j : data.at("queue")) {
        if ((!id.empty() && j.at("asset") != id) || (!job.empty() && j.at("id") != job)) continue;
        if (jobs++ >= static_cast<unsigned>(offset) && queue.size() < static_cast<unsigned>(limit)) queue.push_back(j);
    }
    result["total"] = matches;
    result["jobs"] = jobs;
    return result;
}
}
