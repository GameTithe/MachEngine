#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shlobj.h>

#include "game_project.hpp"
#include "game_version.generated.hpp"
#include "engine/commands/journal.hpp"
#include "engine/modules/resolver.hpp"

#include <array>
#include <memory>
#include <string_view>

namespace maha::studio {
namespace fs = std::filesystem;
using modules::Json;
using modules::ValidationError;

namespace {
constexpr auto pin = "engine.maha.json";

// Keep machine-specific receipts and prompts local, but include the data needed to open a fresh clone.
constexpr std::string_view ignore = R"(/.maha/*
!/.maha/assets/
/.maha/assets/*
!/.maha/assets/objects/
!/.maha/assets/records/
/.maha/wiki/
.obsidian/
.trash/
)";

// Studio and AssetDB compare raw file hashes, including line endings.
constexpr std::string_view attributes = R"(/project.maha.json -text
/engine.maha.json -text
/modules.lock.json -text
/primitive.scene.json -text
/scenes/** -text
/assets/** -text
/.maha/assets/** -text
/Wiki/** -text
)";

bool digest(const Json& field, std::size_t length)
{
    if (!field.is_string()) return false;
    const auto& value = field.get_ref<const std::string&>();
    return value.size() == length && value.find_first_not_of("0123456789abcdef") == std::string::npos;
}

bool valid_pin(const Json& data)
{
    if (!data.is_object() || data.size() != 7 || !data.contains("schema_version") ||
        !data.at("schema_version").is_number_unsigned() || data.at("schema_version") != 1 ||
        !data.contains("engine_api") || !data.at("engine_api").is_number_unsigned() || data.at("engine_api") == 0 ||
        !data.contains("version") || !data.at("version").is_string() || !data.contains("source_revision"))
        return false;
    const auto& version = data.at("version").get_ref<const std::string&>();
    const auto& source = data.at("source_revision");
    return !version.empty() && version.size() <= 80 &&
        version.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ-._+") == std::string::npos &&
        (source.is_null() || digest(source, 40) || digest(source, 64)) && digest(data.value("source_hash", Json{}), 64) &&
        digest(data.value("luau_revision", Json{}), 40) && digest(data.value("toolchain_lock_hash", Json{}), 64);
}

void check_workspace(const fs::path& staging)
{
    // A profile-wide dotfiles repo does not own every game in Documents.
    PWSTR path{};
    const auto status = SHGetKnownFolderPath(FOLDERID_Profile, KF_FLAG_DEFAULT, nullptr, &path);
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> profile(path, &CoTaskMemFree);
    for (auto dir = staging.parent_path(); !dir.empty(); dir = dir.parent_path()) {
        std::error_code error;
        if (SUCCEEDED(status) && path && fs::equivalent(dir, path, error)) break;
        if (fs::exists(fs::symlink_status(dir / ".git")) ||
            (fs::is_directory(dir / "objects") && fs::is_directory(dir / "refs") && fs::exists(dir / "HEAD")) ||
            fs::exists(dir / "project.maha.json") ||
            fs::equivalent(dir, fs::path(u8"" MAHA_SOURCE_ROOT), error)) {
            throw ValidationError("E_GAME_GIT", ".git",
                "엔진이나 기존 저장소 안에는 독립 Git 프로젝트를 만들 수 없습니다. 별도 작업 폴더를 선택해 주세요.");
        }
        if (dir == dir.root_path()) break;
    }
}

void initialize_repository(const fs::path& staging)
{
#ifndef MAHA_STUDIO_GIT
    throw ValidationError("E_GAME_GIT", ".git", "이 에디터 빌드에서 Git을 찾지 못했습니다.");
#else
    check_workspace(fs::canonical(staging));
    if (fs::exists(fs::symlink_status(staging / ".git")))
        throw ValidationError("E_GAME_GIT", ".git", "이미 Git 저장소가 있습니다.");

    const fs::path git(u8"" MAHA_STUDIO_GIT);
    std::wstring args = L"\"" + git.native() +
        L"\" -c core.hooksPath=/dev/null init --quiet --initial-branch=main --template= .";
    // An editor launched from a Git hook can inherit GIT_DIR, GIT_WORK_TREE and custom templates.
    constexpr wchar_t clean[] = L"GIT_CONFIG_GLOBAL=/dev/null\0GIT_CONFIG_NOSYSTEM=1\0GIT_TERMINAL_PROMPT=0\0";
    std::wstring environment(clean, std::size(clean) - 1);
    wchar_t system[MAX_PATH];
    const auto length = GetSystemWindowsDirectoryW(system, MAX_PATH);
    if (!length || length >= MAX_PATH || !git.is_absolute())
        throw ValidationError("E_GAME_GIT", ".git", "Git 실행 환경을 준비할 수 없습니다.");
    environment += L"SystemRoot=";
    environment += system;
    environment += L'\0';
    STARTUPINFOW startup{sizeof(STARTUPINFOW)};
    PROCESS_INFORMATION child{};
    if (!CreateProcessW(git.c_str(), args.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
                        environment.data(), staging.c_str(), &startup, &child))
        throw ValidationError("E_GAME_GIT", ".git", "Git을 실행할 수 없습니다. 설치 상태를 확인해 주세요.");
    CloseHandle(child.hThread);
    const auto wait = WaitForSingleObject(child.hProcess, 15000);
    if (wait != WAIT_OBJECT_0) {
        TerminateProcess(child.hProcess, 1);
        WaitForSingleObject(child.hProcess, 2000);
    }
    DWORD code{};
    const bool ok = wait == WAIT_OBJECT_0 && GetExitCodeProcess(child.hProcess, &code) && code == 0;
    CloseHandle(child.hProcess);
    if (!ok || !fs::is_regular_file(staging / ".git/HEAD"))
        throw ValidationError("E_GAME_GIT", ".git", "독립 Git 저장소를 만들 수 없습니다.");
#endif
}
}

Json engine_version()
{
    const std::string revision = MAHA_GAME_REVISION;
    const std::string source = MAHA_GAME_SOURCE_HASH;
    const auto version = (revision.empty() ? "archive" : revision.substr(0, 12)) + "+" + source.substr(0, 8);
    return {{"schema_version", 1}, {"engine_api", 1}, {"version", version},
            {"source_revision", revision.empty() ? Json(nullptr) : Json(revision)},
            {"source_hash", source}, {"toolchain_lock_hash", MAHA_GAME_TOOLCHAIN}, {"luau_revision", MAHA_GAME_LUAU}};
}

Json game_project_info(const fs::path& root)
{
    const auto git = root.empty() ? INVALID_FILE_ATTRIBUTES : GetFileAttributesW((root / ".git").c_str());
    Json info{{"engine", engine_version()}, {"pinned", nullptr}, {"pin_hash", ""}, {"status", "invalid"},
              {"git", git != INVALID_FILE_ATTRIBUTES && (git & FILE_ATTRIBUTE_DIRECTORY) != 0 &&
                      !(git & FILE_ATTRIBUTE_REPARSE_POINT)}};
    if (root.empty()) {
        info["status"] = "unversioned";
        return info;
    }
    const auto file = CreateFileW((root / pin).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                                  nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        if (GetLastError() == ERROR_FILE_NOT_FOUND) info["status"] = "unversioned";
        return info;
    }
    std::array<char, 4096> buffer;
    BY_HANDLE_FILE_INFORMATION metadata{};
    DWORD count{};
    const bool read = GetFileInformationByHandle(file, &metadata) && metadata.nNumberOfLinks == 1 &&
        !(metadata.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) &&
        metadata.nFileSizeHigh == 0 && metadata.nFileSizeLow <= buffer.size() &&
        ReadFile(file, buffer.data(), metadata.nFileSizeLow, &count, nullptr) && count == metadata.nFileSizeLow;
    CloseHandle(file);
    if (!read) return info;
    const std::string_view bytes(buffer.data(), count);
    auto value = Json::parse(bytes, nullptr, false);
    if (!valid_pin(value)) return info;
    info["status"] = value == info.at("engine") ? "current" : "mismatch";
    info["pin_hash"] = modules::sha256(bytes);
    info["pinned"] = std::move(value);
    return info;
}

void prepare_game_project(const fs::path& staging, bool initialize_git)
{
    if (!staging.filename().native().starts_with(L".maha-create-") || !fs::is_regular_file(staging / "project.maha.json"))
        throw ValidationError("E_PROJECT_CREATE", pin, "새 프로젝트의 준비 폴더가 필요합니다.");
    if (initialize_git) initialize_repository(staging);
    modules::create_file_atomically(staging / pin, engine_version().dump(2) + '\n');
    modules::create_file_atomically(staging / ".gitignore", ignore);
    modules::create_file_atomically(staging / ".gitattributes", attributes);
}

void update_engine_pin(const fs::path& root, const std::string& expected_hash, const std::string& expected_project_id)
{
    if (root.empty()) throw ValidationError("E_ENGINE_PIN", pin, "프로젝트를 먼저 열어 주세요.");
    commands::with_project_snapshot(root, [&](const commands::ProjectSnapshot& snapshot) {
        if (!expected_project_id.empty() && snapshot.document.at("project_id") != expected_project_id)
            throw ValidationError("E_STALE_REVISION", pin, "다른 프로젝트입니다. 다시 불러오세요.");
        const auto info = game_project_info(root);
        if (info.at("status") == "invalid")
            throw ValidationError("E_ENGINE_PIN", pin, "엔진 버전 파일을 먼저 확인해 주세요.");
        if (info.at("pin_hash") != expected_hash)
            throw ValidationError("E_STALE_REVISION", pin, "엔진 버전 파일이 변경됐습니다. 다시 불러오세요.");
        const auto bytes = info.at("engine").dump(2) + '\n';
        if (info.at("status") == "unversioned") modules::create_file_atomically(root / pin, bytes);
        if (info.at("status") == "mismatch") modules::replace_file_atomically(root / pin, bytes);
        return Json{};
    });
}
}
