#pragma once

#include "engine/render/dx12_renderer.hpp"

#include <windows.h>
#include <stdexcept>

namespace maha::dx12_test {

// Only the test process may opt into WARP. Never fall back after a hardware error.
inline bool use_warp()
{
    wchar_t value[2]{};
    return GetEnvironmentVariableW(L"MAHA_TEST_WARP", value, 2) == 1 && value[0] == L'1';
}

inline auto create_renderer(void* window, unsigned width, unsigned height,
                            bool debug = false, std::string_view shader = {})
{
    const bool software = use_warp();
    auto renderer = render::Dx12Renderer::create(window, width, height, debug, shader, software);
    if (renderer && renderer->stats().software_adapter != software)
        throw std::runtime_error("DX12 test did not use the requested adapter class");
    return renderer;
}

} // namespace maha::dx12_test
