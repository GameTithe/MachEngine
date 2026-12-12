#include "tools/ibl_cook/cook.hpp"

#include <iostream>
#include <string_view>

int wmain(int argc, wchar_t** argv)
{
    using maha::kernel::Diagnostic;
    using maha::pbr::cook_ibl;
    using nlohmann::json;
    const auto failed = [](const Diagnostic& error) {
        std::cout << json{{"status", "failed"}, {"code", error.code}, {"message", error.message}, {"path", error.path}}
            .dump(-1, ' ', false, json::error_handler_t::replace) << '\n';
        return 1;
    };
    if (argc != 6 || std::wstring_view(argv[1]) != L"cook" || std::wstring_view(argv[2]) != L"--source" ||
        std::wstring_view(argv[4]) != L"--cache") {
        return failed({"E_ARGUMENT", "Use ibl_cook cook --source FILE --cache DIR"});
    }
    auto result = cook_ibl(argv[3], argv[5]);
    if (!result) return failed(result.error());
    std::cout << json{{"status", "succeeded"}, {"result", std::move(*result)}}.dump() << '\n';
    return 0;
}
