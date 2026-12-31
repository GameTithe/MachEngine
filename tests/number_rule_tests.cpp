#include "engine/script/number_rule.hpp"

#include <array>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>

namespace {

using maha::script::NumberRule;
using namespace std::literals;

constexpr std::array keys{"x"sv};
constexpr std::array rows{2., 5., 2.};
constexpr auto identity = "return function(frame) return frame.x end"sv;
constexpr double infinity = std::numeric_limits<double>::infinity();
constexpr double nan_value = std::numeric_limits<double>::quiet_NaN();

void check(bool condition, std::string_view reason)
{
    if (!condition) {
        throw std::runtime_error(std::string(reason));
    }
}

template <class Action>
void rejects(Action action, std::string_view fragment = "rule.luau:")
{
    try {
        action();
    } catch (const std::invalid_argument& error) {
        const std::string_view message(error.what());
        check(message.starts_with("rule.luau:") && message.find(fragment) != message.npos &&
                message.find_first_of("\r\n") == message.npos && message.size() < 320,
            "unexpected diagnostic, wanted '" + std::string(fragment) + "', got '" + std::string(message) + "'");
        return;
    }
    throw std::runtime_error("expected rule rejection: " + std::string(fragment));
}

void invalid_rule(std::string_view source, std::string_view fragment = "rule.luau:")
{
    rejects([&] { NumberRule::evaluate(source, keys, rows, 0, 100); }, fragment);
}

void valid_batches()
{
    constexpr std::array fields{"progress"sv, "base_points"sv, "perfect_start"sv, "top_start"sv};
    constexpr auto source = R"(return function(frame): number
    local points = frame.base_points
    if frame.progress >= frame.perfect_start then
        points *= 2
    elseif frame.progress >= frame.top_start then
        points *= 1.5
    end
    return math.clamp(math.floor(points), 0, 10000)
end)"sv;
    std::vector<double> inputs;
    std::vector<double> expected;
    for (int i = 0; i < 1000; ++i) {
        inputs.insert(inputs.end(), {i / 1000., 101., 0.95, 0.8});
        expected.push_back(i >= 950 ? 202. : i >= 800 ? 151. : 101.);
    }
    check(NumberRule::evaluate(source, fields, inputs, 0, 10000) == expected, "score thresholds");
    check(NumberRule::evaluate(source, fields, inputs, 0, 10000) == expected, "repeatable scores");

    constexpr std::array many_keys{"a"sv, "b"sv, "c"sv, "d"sv, "e"sv, "f"sv, "g"sv, "h"sv,
        "i"sv, "j"sv, "k"sv, "l"sv, "m"sv, "n"sv, "o"sv, "_p1"sv};
    std::vector<double> full(16 * 2048, 4.);
    std::string padded = "return function(f) return f.a + f._p1 end";
    padded.resize(8192, ' ');
    check(NumberRule::evaluate(padded, many_keys, full, 8, 8) == std::vector<double>(2048, 8.), "inclusive limits");
    check(NumberRule::evaluate(R"(return function(f)
    local n = 0
    local function add(x) n += x end
    for i = 1, f.x do add(1) end
    return math.max(math.min(n,10), math.abs(-1))
end)", keys, rows, 2, 5) == std::vector<double>{2., 5., 2.}, "local state must be per frame");
}

void invalid_inputs()
{
    invalid_rule("");
    invalid_rule(std::string(8193, ' '));
    invalid_rule("return function(f) return 1 end\0more"sv);
    rejects([] { NumberRule::evaluate(identity, {}, rows, 0, 100); });
    rejects([] { NumberRule::evaluate(identity, keys, {}, 0, 100); });
    rejects([] { NumberRule::evaluate(identity, keys, std::vector<double>(2049), 0, 100); });
    rejects([] { NumberRule::evaluate(identity, std::array{"x"sv, "y"sv}, rows, 0, 100); });
    rejects([] { NumberRule::evaluate(identity, std::array{"x"sv, "x"sv}, std::array{2., 3.}, 0, 100); });
    rejects([] { NumberRule::evaluate(identity, std::array<std::string_view, 17>{}, std::array<double, 17>{}, 0, 100); });
    for (auto key : {""sv, " x"sv, "x "sv, "x.y"sv, "x\0y"sv, "3x"sv, "end"sv, "local"sv, "x-y"sv}) {
        rejects([&] { NumberRule::evaluate(identity, std::array{key}, rows, 0, 100); });
    }
    rejects([] { NumberRule::evaluate(identity, keys, rows, 100, 0); });
    for (double value : {infinity, -infinity, nan_value}) {
        rejects([&] { NumberRule::evaluate(identity, keys, rows, value, 100); });
        rejects([&] { NumberRule::evaluate(identity, keys, rows, 0, value); });
        rejects([&] { NumberRule::evaluate(identity, keys, std::array{1., value}, 0, 100); }, "row 2");
    }
}

void invalid_scripts()
{
    invalid_rule("return function(f)\n return +\nend", "rule.luau:2:");
    std::string excessive_locals = "return function(f)\n";
    for (int i = 0; i < 256; ++i) {
        excessive_locals += "local v" + std::to_string(i) + " = 1\n";
    }
    invalid_rule(excessive_locals + "return 1 end", "registers");
    invalid_rule("return 1");
    invalid_rule("return function() return 1 end");
    invalid_rule("return function(f, ...) return 1 end");
    invalid_rule("return function(f, g) return 1 end");
    invalid_rule("return function(f) return 1 end, 3");
    invalid_rule("local i = 0; return function(f) i += 1; return i end");
    for (auto result : {"", "nil", "false", "{}", "'3'", "1, 2", "1, nil"}) {
        invalid_rule("return function(f)\n return "s + result + "\nend", "exactly one numeric");
    }
    for (auto result : {"0/0", "1/0", "-1/0", "-0.01", "101", "math.sqrt(-1)"}) {
        invalid_rule("return function(f)\n return "s + result + "\nend", "out-of-range");
    }
    invalid_rule("return function(f)\n if f.x > 2 then\n  return -1\n end\n return f.x\nend", "rule.luau:3: row 2:");
    invalid_rule("return function(f) return 101 end", "result 101, expected [0, 100]");
    invalid_rule("return function(f)\n return f.missing + 1\nend", "rule.luau:2: row 1:");
    invalid_rule("return function(f)\n f.x = 8\n return f.x\nend", "rule.luau:2: row 1:");
}

void isolation_and_limits()
{
    for (auto expression : {"require('x')", "io.open('x')", "os.clock()", "debug.info(1,'l')", "coroutine.running()",
             "getfenv()", "setmetatable(f,{})", "_G", "game", "string.rep('x', 10)", "buffer.create(10)",
             "math.random()", "math.randomseed(7)", "math['rand' .. 'om']()"}) {
        invalid_rule("--!optimize 2\nreturn function(f)\n return "s + expression + "\nend", "rule.luau:3:");
    }
    invalid_rule("return function(f) math = {}; return 1 end");
    invalid_rule("return function(f) math.floor = nil; return 1 end");
    invalid_rule("return function(f) for k,v in f do return v end return 1 end", "numeric for");
    invalid_rule("return function(f)\n while true do end\nend", "execution limit");
    invalid_rule("return function(f) for i=1,1e100 do end return 1 end", "execution limit");
    rejects([] {
        NumberRule::evaluate("return function(f) for i=1,200 do end return 1 end", keys, std::vector<double>(2048), 0, 1);
    }, "execution limit");
    invalid_rule("return function(f) local s='a'; for i=1,30 do s=s..s end; return #s end", "memory limit");
    check(NumberRule::evaluate(identity, keys, rows, 2, 5) == std::vector<double>{2., 5., 2.}, "recovery after failure");
}

} // namespace

int main()
{
    try {
        valid_batches();
        invalid_inputs();
        invalid_scripts();
        isolation_and_limits();
        std::cout << "NumberRule scores, boundaries, diagnostics, sandbox and recovery passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
