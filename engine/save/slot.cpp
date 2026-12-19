#include "engine/save/slot.hpp"

#include "engine/modules/resolver.hpp"
#include "engine/save/arena_codec.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shlobj.h>

#include <memory>
#include <optional>

namespace maha::save {
namespace {

namespace fs = std::filesystem;

[[noreturn]] void fail(const char* code, const char* message)
{
    throw modules::ValidationError(code, "state.persist", message);
}

fs::path local_app_data()
{
    PWSTR path{};
    const auto status = SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DEFAULT, nullptr, &path);
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> scope(path, &CoTaskMemFree);
    if (FAILED(status) || !path) fail("E_SAVE_DIRECTORY", "Cannot locate local game data");
    return path;
}

fs::path game_directory(const fs::path& test_root, const Build& build)
{
    if (build.project == kernel::Uuid{}) fail("E_SAVE_GAME", "Missing game ID");
    auto root = test_root.empty() ? local_app_data() : test_root;
    for (const auto& name : {std::string("MachEngine"), std::string("Games"), build.project.str()}) {
        root /= name;
        if (!CreateDirectoryW(root.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
            fail("E_SAVE_DIRECTORY", "Cannot create the game data directory");
        }
        const auto flags = GetFileAttributesW(root.c_str());
        if (flags == INVALID_FILE_ATTRIBUTES || !(flags & FILE_ATTRIBUTE_DIRECTORY) ||
            (flags & FILE_ATTRIBUTE_REPARSE_POINT)) fail("E_SAVE_DIRECTORY", "Expected a local game data directory");
    }
    return root;
}

struct Close {
    void operator()(HANDLE handle) const noexcept { CloseHandle(handle); }
};
using File = std::unique_ptr<void, Close>;

File open(const fs::path& path, bool lock = false)
{
    const auto handle = CreateFileW(path.c_str(), GENERIC_READ, lock ? 0 : FILE_SHARE_READ, nullptr,
        lock ? OPEN_ALWAYS : OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        const auto error = GetLastError();
        if (!lock && error == ERROR_FILE_NOT_FOUND) return {};
        if (error == ERROR_SHARING_VIOLATION) fail("E_SAVE_BUSY", "The save slot is in use");
        fail("E_SAVE_IO", "Cannot open the save slot");
    }
    File result(handle);
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(handle, &info) || info.dwFileAttributes &
        (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT) || info.nNumberOfLinks != 1) {
        fail("E_SAVE_IO", "Expected a regular save file");
    }
    return result;
}

std::optional<std::string> read_bytes(const fs::path& path)
{
    const auto file = open(path);
    if (!file) return {};
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file.get(), &size) || size.QuadPart < 2 || size.QuadPart > Slot::max_bytes) {
        fail("E_SAVE_SIZE", "Save file has an invalid size");
    }
    std::string result(static_cast<std::size_t>(size.QuadPart), '\0');
    DWORD read{};
    if (!ReadFile(file.get(), result.data(), static_cast<DWORD>(result.size()), &read, nullptr) || read != result.size()) {
        fail("E_SAVE_IO", "Incomplete read of the save file");
    }
    return result;
}

struct Pending {
    fs::path path;
    ~Pending() { DeleteFileW(path.c_str()); }
};

}

Result Slot::write(const Build& build, const arena::Checkpoint& state) const
{
    const auto directory = game_directory(test_root_, build);
    const auto lease = open(directory / "save.lock", true);
    const auto current = directory / "save.json";
    const auto previous = directory / "save.previous.json";
    const auto bytes = detail::encode(build, state);
    const auto old = read_bytes(current);
    if (old) {
        // Refuse to overwrite progress owned by unavailable modules or a future version.
        detail::decode(build, *old);
    }
    const Pending pending{directory / ("save." + kernel::Uuid::generate().str() + ".pending")};
    // This helper writes a unique sibling, flushes its handle, closes it and publishes with write-through.
    modules::replace_file_atomically(pending.path, bytes);
    const auto reread = read_bytes(pending.path);
    if (!reread || *reread != bytes) fail("E_SAVE_IO", "Staged save did not round-trip");
    auto verified = detail::decode(build, *reread);
    if (old) {
        modules::replace_file_atomically(previous, *old);
        if (read_bytes(previous) != old) fail("E_SAVE_IO", "Previous save could not be preserved");
    }
    if (!MoveFileExW(pending.path.c_str(), current.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        fail("E_SAVE_IO", "Cannot publish the verified save");
    }
    verified.backup = old.has_value();
    return verified;
}

Result Slot::read(const Build& build) const
{
    const auto directory = game_directory(test_root_, build);
    const auto lease = open(directory / "save.lock", true);
    const auto bytes = read_bytes(directory / "save.json");
    if (!bytes) fail("E_SAVE_MISSING", "No quick save exists for this project");
    auto result = detail::decode(build, *bytes);
    result.backup = GetFileAttributesW((directory / "save.previous.json").c_str()) != INVALID_FILE_ATTRIBUTES;
    return result;
}

}
