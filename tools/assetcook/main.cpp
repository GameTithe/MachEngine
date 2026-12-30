#include "tools/assetcook/cook.hpp"

#include <iostream>
#include <map>

namespace {

using maha::modules::Json;
using maha::modules::ValidationError;

std::string utf8(std::wstring_view argument)
{
    const auto value = std::filesystem::path(argument).u8string();
    return {value.begin(), value.end()};
}

[[noreturn]] void argument_error()
{
    throw ValidationError("E_ARGUMENT", "", "Use assetcook cook --project DIR --source FILE [--id UUID|--initial-id UUID] [--variants FILE] [--style pbr|toon] [--target PROFILE], list --project DIR or roundtrip --project DIR --scene FILE");
}

Json run(int argc, wchar_t** argv)
{
    if (argc < 2) argument_error();
    const auto command = std::wstring_view(argv[1]);
    std::map<std::wstring_view, std::wstring_view> options;
    for (int i = 2; i < argc; i += 2) {
        const std::wstring_view flag = argv[i];
        if (i + 1 >= argc || !flag.starts_with(L"--") || !options.emplace(flag, argv[i + 1]).second) argument_error();
    }
    auto take = [&](std::wstring_view flag, std::wstring_view fallback = {}) {
        const auto it = options.find(flag);
        if (it == options.end()) return fallback;
        const auto value = it->second;
        options.erase(it);
        if (value.empty()) argument_error();
        return value;
    };
    const auto project = take(L"--project");
    if (project.empty()) argument_error();
    if (command == L"list" && options.empty()) return maha::assets::list_cooked_assets(project);
    if (command == L"roundtrip") {
        const auto scene = take(L"--scene");
        if (scene.empty() || !options.empty()) argument_error();
        return maha::assets::roundtrip_scene(project, scene);
    }
    if (command != L"cook") argument_error();
    maha::assets::CookRequest request;
    request.project = project;
    request.source = take(L"--source");
    request.variants = take(L"--variants");
    const auto id = take(L"--id");
    if (!id.empty()) request.asset_id = utf8(id);
    const auto initial = take(L"--initial-id");
    if (!initial.empty()) request.initial_asset_id = utf8(initial);
    request.style = utf8(take(L"--style", L"pbr"));
    request.target = utf8(take(L"--target", L"windows-x64"));
    if (request.source.empty() || !options.empty()) argument_error();
    return maha::assets::cook(request);
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    try {
        std::cout << Json{{"status", "succeeded"}, {"result", run(argc, argv)}}.dump() << '\n';
        return 0;
    } catch (const ValidationError& error) {
        std::cout << Json{{"status", "failed"}, {"code", error.code}, {"message", error.what()},
            {"path", error.location}}.dump() << '\n';
    } catch (const std::exception& error) {
        std::cout << Json{{"status", "failed"}, {"code", "E_ASSET_IO"}, {"message", error.what()}}
            .dump(-1, ' ', false, Json::error_handler_t::replace) << '\n';
    }
    return 1;
}
