#include "apps/player/frame_timing.hpp"
#include "apps/player/render_motion.hpp"
#include "apps/player/frame_pacer.hpp"

#include <cmath>
#include <iostream>
#include <stdexcept>

namespace {
void check(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

void close_to(double value, double expected)
{
    check(std::abs(value - expected) < 1e-8, "Unexpected interpolated coordinate");
}
}

int main()
try {
    using namespace maha;
    using namespace std::chrono_literals;
    using runtime::FrameRate;
    check(FrameRate::parse(L"").fps == 60 && FrameRate::parse(L"invalid").fps == 60 &&
          !FrameRate::parse(L"60").interpolate(), "Default playback should present the latest tick");
    check(FrameRate::parse(L"0").interval() == 0ns && FrameRate::parse(L"0").interpolate(), "Uncapped cadence");
    runtime::FramePacer uncapped(FrameRate{0});
    uncapped.wait();
    const auto before_wait = std::chrono::steady_clock::now();
    runtime::FramePacer realtime(FrameRate{60});
    realtime.wait();
    realtime.wait();
    check(std::chrono::steady_clock::now() - before_wait >= FrameRate{60}.interval(),
          "The second frame must wait for the first real-time deadline");
    for (auto rate : {FrameRate{}, FrameRate::parse(L"144")}) {
        kernel::FixedClock clock;
        for (unsigned i = 0; i < rate.fps; ++i) clock.advance(rate.interval()).value();
        check(clock.ticks() == 60, "Render rate changed simulation time");
    }
    kernel::FixedClock clock;
    clock.advance(25ms).value();
    close_to(clock.fraction(), .5);

    runtime::PendingResize size;
    const auto start = std::chrono::steady_clock::time_point{};
    size.request(640, 360, start, false);
    check(size.take(start) == std::pair{640u, 360u}, "First extent was delayed");
    for (int i = 1; i <= 20; ++i) {
        const auto now = start + i * 100ms;
        size.request(640 + i, 360, now, true);
        check(!size.take(now), "Rebuilt the swap chain mid-drag");
    }
    size.request(660, 360, start + 2140ms, true);
    check(size.take(start + 2150ms) == std::pair{660u, 360u} && !size.take(start + 3s),
          "Latest stable extent must be applied exactly once");
    size.request(800, 600, start + 4s, true);
    size.request(0, 0, start + 4s, true);
    check(size.take(start + 4s) == std::pair{0u, 0u} && !size.take(start + 5s),
          "Minimize must immediately cancel pending resize");

    runtime::RenderMotion motion;
    const auto actor = kernel::Uuid::generate();
    auto sample = [&](unsigned tick, double x, double alpha, double expected,
                      unsigned epoch = 1, unsigned width = 800) {
        contracts::RenderSnapshot frame;
        frame.tick = tick;
        frame.world_epoch = epoch;
        auto world = kernel::Mat4::identity();
        world.rows[3][0] = x;
        frame.draws.push_back({"builtin.cube", world, {}, actor});
        auto view = camera::make_perspective_view({x,0,2}, 0, 0, {}, {}, tick, width, 600).value();
        motion.apply(frame, view, {x,0,0}, alpha);
        close_to(frame.draws.front().world.rows[3][0], expected);
        close_to(view.description.position_m.x, expected);
        const auto ray = camera::view_ray(view.sample, {width / 2.0, 300}).value();
        close_to(ray.origin_m.x, expected + view.description.near_m);
        close_to(ray.unit_direction.x, 1);
        check(frame.tick == tick && view.sample.id == tick, "Presentation changed the simulation tick");
    };
    sample(1, 0, .5, 0);
    sample(2, .4, .25, .1);
    sample(2, .4, .75, .3);
    sample(3, .6, .5, .5);
    sample(5, .8, .5, .8);
    sample(6, 1, .5, 1, 2);
    sample(7, 1.2, .5, 1.2, 2, 960);
    sample(8, 9, .5, 9, 2, 960);
    motion.reset();
    sample(9, 9.1, .5, 9.1, 2, 960);
    return 0;
}
catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
