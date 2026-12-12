#pragma once

#include "engine/modules/catalog.hpp"
#include "engine/render/dx12_renderer.hpp"

#include <chrono>
#include <optional>
#include <vector>

namespace maha::runtime {

class Benchmark {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr unsigned width = 1920;
    static constexpr unsigned height = 1080;

    static std::optional<Benchmark> from_request(const modules::Json& request, Clock::time_point startup);
    static std::string_view movement(std::uint64_t tick);

    bool complete(Clock::time_point now) const;
    Clock::time_point prepare_frame(render::Dx12Renderer& renderer, Clock::time_point started);
    void submitted(Clock::time_point started);
    void observe_camera(std::uint64_t tick, kernel::Vec3 position, const kernel::Mat4& view_projection);
    modules::Json finish(render::Dx12Renderer& renderer, Clock::time_point ended);

private:
    Benchmark(std::chrono::seconds warmup, std::chrono::seconds measurement, Clock::time_point startup);

    std::chrono::seconds warmup_;
    std::chrono::seconds measurement_;
    Clock::time_point startup_;
    std::optional<Clock::time_point> first_present_;
    std::optional<Clock::time_point> measuring_since_;
    std::uint64_t first_measured_frame_{};
    std::vector<double> cpu_times_;
    modules::Json camera_samples_ = modules::Json::array();
};

}
