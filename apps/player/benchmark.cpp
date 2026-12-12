#include "apps/player/benchmark.hpp"

#include "engine/kernel/fixed_clock.hpp"

#include <algorithm>
#include <array>
#include <cmath>

namespace maha::runtime {
namespace {

using modules::Json;
using modules::ValidationError;
using namespace std::chrono;

seconds read_duration(const Json& request, const char* key, unsigned fallback, unsigned maximum)
{
    if (!request.contains(key)) return seconds(fallback);
    const auto& value = request.at(key);
    if (!value.is_number_integer() || value < 0 || value > maximum) {
        throw ValidationError("E_BENCHMARK", key, "Benchmark duration must be an integer in range");
    }
    return seconds(value.get<unsigned>());
}

double milliseconds(Benchmark::Clock::duration elapsed)
{
    return duration_cast<std::chrono::duration<double, std::milli>>(elapsed).count();
}

double elapsed_seconds(Benchmark::Clock::duration elapsed)
{
    return std::chrono::duration<double>(elapsed).count();
}

std::array<double, 2> percentiles(std::vector<double>& samples)
{
    std::ranges::sort(samples);
    const auto rank = [&](std::size_t percentile) { return (percentile * samples.size() + 99) / 100 - 1; };
    return {samples[rank(50)], samples[rank(95)]};
}

}

std::optional<Benchmark> Benchmark::from_request(const Json& request, Clock::time_point startup)
{
    if (!request.contains("benchmark_seconds")) {
        if (request.contains("warmup_seconds")) {
            throw ValidationError("E_BENCHMARK", "warmup_seconds", "Warmup requires a benchmark duration");
        }
        return std::nullopt;
    }
    const auto measured = read_duration(request, "benchmark_seconds", 0, 600);
    const auto warmup = read_duration(request, "warmup_seconds", 0, 60);
    if (measured.count() == 0 || request.value("headless", false) || request.value("ticks", std::uint64_t{}) != 0
        || !request.contains("arena")) {
        throw ValidationError("E_BENCHMARK", "benchmark_seconds", "Benchmark requires a visible arena and a positive wall duration");
    }
    return Benchmark(warmup, measured, startup);
}

Benchmark::Benchmark(seconds warmup, seconds measurement, Clock::time_point startup)
    : warmup_(warmup), measurement_(measurement), startup_(startup)
{
    cpu_times_.reserve(static_cast<std::size_t>(measurement.count()) * 120);
}

std::string_view Benchmark::movement(std::uint64_t tick)
{
    constexpr auto lateral_ticks = kernel::FixedClock::ticks_per_second;
    constexpr std::uint64_t retreat_ticks = 96;
    if (tick <= retreat_ticks) return "S";
    return (tick - retreat_ticks - 1) / lateral_ticks % 2 == 0 ? "D" : "A";
}

bool Benchmark::complete(Clock::time_point now) const
{
    return measuring_since_ && now - *measuring_since_ >= measurement_;
}

Benchmark::Clock::time_point Benchmark::prepare_frame(render::Dx12Renderer& renderer, Clock::time_point started)
{
    if (first_present_ && !measuring_since_ && started - *first_present_ >= warmup_) {
        if (auto enabled = renderer.begin_measurement(); !enabled) {
            throw ValidationError(enabled.error().code, enabled.error().path, enabled.error().message);
        }
        first_measured_frame_ = renderer.stats().submitted_frames + 1;
        measuring_since_ = Clock::now();
        return *measuring_since_;
    }
    return started;
}

void Benchmark::submitted(Clock::time_point started)
{
    const auto now = Clock::now();
    if (!first_present_) first_present_ = now;
    if (measuring_since_) cpu_times_.push_back(milliseconds(now - started));
}

void Benchmark::observe_camera(std::uint64_t tick, kernel::Vec3 position, const kernel::Mat4& view_projection)
{
    if (tick == 1 || tick % kernel::FixedClock::ticks_per_second == 0) {
        camera_samples_.push_back({{"tick", tick}, {"position_m", {position.x, position.y, position.z}},
            {"view_projection", view_projection.rows}});
    }
}

Json Benchmark::finish(render::Dx12Renderer& renderer, Clock::time_point ended)
{
    if (!complete(ended) || cpu_times_.empty() || camera_samples_.empty()) {
        throw ValidationError("E_BENCHMARK_INTERRUPTED", "benchmark_seconds", "Benchmark did not finish its requested measurement");
    }
    auto result = renderer.end_measurement();
    if (!result) throw ValidationError(result.error().code, result.error().path, result.error().message);
    const auto& metrics = *result;
    if (metrics.adapter.empty() || metrics.frames.size() != cpu_times_.size()) {
        throw ValidationError("E_BENCHMARK_SAMPLES", "benchmark", "CPU and GPU samples do not cover the same submitted frames");
    }
    std::vector<double> gpu_times;
    gpu_times.reserve(metrics.frames.size());
    for (const auto& frame : metrics.frames) {
        if (frame.submitted_frame != first_measured_frame_ + gpu_times.size() || !std::isfinite(frame.gpu_ms) || frame.gpu_ms <= 0) {
            throw ValidationError("E_BENCHMARK_SAMPLES", "benchmark", "GPU sample order or duration is invalid");
        }
        gpu_times.push_back(frame.gpu_ms);
    }
    const auto cpu = percentiles(cpu_times_);
    const auto gpu = percentiles(gpu_times);
    return {
        {"width", width}, {"height", height}, {"vsync", false},
        {"warmup_seconds", warmup_.count()}, {"actual_warmup_seconds", elapsed_seconds(*measuring_since_ - *first_present_)},
        {"benchmark_seconds", measurement_.count()}, {"actual_benchmark_seconds", elapsed_seconds(ended - *measuring_since_)},
        {"startup_ms", milliseconds(*first_present_ - startup_)},
        {"cpu_frame_p50_ms", cpu[0]}, {"cpu_frame_p95_ms", cpu[1]},
        {"gpu_frame_p50_ms", gpu[0]}, {"gpu_frame_p95_ms", gpu[1]},
        {"cpu_samples", cpu_times_.size()}, {"gpu_samples", gpu_times.size()},
        {"local_memory_peak_bytes", metrics.local_memory_available ? Json(metrics.local_memory_peak_bytes) : Json(nullptr)},
        {"shader_compile_ms", metrics.shader_compile_ms}, {"adapter", metrics.adapter},
        {"driver", metrics.driver ? Json(*metrics.driver) : Json(nullptr)},
        {"camera_path", "arena-retreat-strafe-v1"}, {"camera_samples", std::move(camera_samples_)},
    };
}

}
