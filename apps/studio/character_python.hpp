#pragma once

#include <filesystem>
#include <sstream>
#include <string>

namespace maha::studio {
inline std::filesystem::path character_python(const std::filesystem::path& configured,
                                              const std::filesystem::path& profile,
                                              const std::wstring& search_path)
{
    namespace fs = std::filesystem;
    auto valid = [](const fs::path& path) {
        std::error_code error;
        return path.is_absolute() && fs::is_regular_file(path, error) &&
               fs::file_size(path, error) > 0 && !error;
    };
    if (!configured.empty()) return valid(configured) ? configured : fs::path{};
    const auto venv = profile / L"MachAI/.venv/Scripts/python.exe";
    if (valid(venv)) return venv;

    // CreateProcess의 기본 검색은 현재 프로젝트의 python.exe를 먼저 실행할 수 있다.
    std::wistringstream directories(search_path);
    for (std::wstring directory; std::getline(directories, directory, L';');) {
        if (directory.size() >= 2 && directory.front() == L'"' && directory.back() == L'"')
            directory = directory.substr(1, directory.size() - 2);
        const auto candidate = fs::path(directory) / L"python.exe";
        if (valid(candidate)) return candidate;
    }
    return {};
}
}
