#include "engine/script/number_rule.hpp"

#include <Luau/BytecodeBuilder.h>
#include <Luau/Compiler.h>
#include <Luau/Parser.h>
#include <lua.h>
#include <lualib.h>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <format>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>

namespace maha::script {
namespace {

using Clock = std::chrono::steady_clock;
constexpr std::size_t source_limit = 8192;
constexpr std::size_t memory_limit = 4 * 1024 * 1024;

[[noreturn]] void fail(std::string_view message, unsigned line = 1, std::size_t row = 0)
{
    constexpr std::string_view prefix = "rule.luau:";
    if (message.starts_with(prefix)) {
        const auto* end = message.data() + message.size();
        const auto parsed = std::from_chars(message.data() + prefix.size(), end, line);
        if (parsed.ec == std::errc{} && parsed.ptr < end && *parsed.ptr == ':') {
            message.remove_prefix(parsed.ptr + 1 - message.data());
            if (message.starts_with(' ')) {
                message.remove_prefix(1);
            }
        }
    }
    std::string text = "rule.luau:" + std::to_string(line) + ": ";
    if (row) {
        text += "row " + std::to_string(row) + ": ";
    }
    for (const unsigned char ch : message.substr(0, 256)) {
        text += ch >= 32 && ch < 127 ? static_cast<char>(ch) : '?';
    }
    throw std::invalid_argument(text);
}

void validate(std::string_view source, std::span<const std::string_view> keys,
    std::span<const double> rows, double minimum, double maximum)
{
    if (source.empty() || source.size() > source_limit || source.find('\0') != source.npos) {
        fail("expected 1 to 8192 bytes of Luau source without NUL");
    }
    if (keys.empty() || keys.size() > 16 || rows.empty() || rows.size() % keys.size() || rows.size() / keys.size() > 2048) {
        fail("expected 1 to 16 keys and 1 to 2048 complete rows");
    }
    if (!std::isfinite(minimum) || !std::isfinite(maximum) || minimum > maximum) {
        fail("invalid result bounds");
    }
    Luau::Allocator allocator;
    Luau::AstNameTable names(allocator);
    for (std::size_t i = 0; i < keys.size(); ++i) {
        const auto key = keys[i];
        const auto previous = keys.first(i);
        if (key.empty() || key.size() > source_limit || std::ranges::find(previous, key) != previous.end()) {
            fail("expected unique, nonempty frame keys");
        }
        Luau::Lexer lexer(key.data(), key.size(), names);
        const auto& token = lexer.next();
        if (token.type != Luau::Lexeme::Name || token.location.begin != Luau::Position{0, 0} || lexer.getOffset() != key.size()) {
            fail("expected a Luau identifier as frame key");
        }
    }
    for (std::size_t i = 0; i < rows.size(); ++i) {
        if (!std::isfinite(rows[i])) {
            fail("expected finite frame values", 1, i / keys.size() + 1);
        }
    }
}

struct RuleVisitor final : Luau::AstVisitor {
    bool visit(Luau::AstExprGlobal* node) override
    {
        if (node->name != "math") {
            fail("only the math global is available", node->location.begin.line + 1);
        }
        return true;
    }

    bool visit(Luau::AstStatForIn* node) override
    {
        // Hash iteration order is not part of the numeric rule contract.
        fail("use a numeric for loop", node->location.begin.line + 1);
    }

    bool visit(Luau::AstExprFunction* node) override
    {
        if (node->attributes.size) {
            fail("function attributes are not permitted", node->location.begin.line + 1);
        }
        return true;
    }
};

std::string compile(std::string_view source)
{
    Luau::Allocator allocator;
    Luau::AstNameTable names(allocator);
    auto parsed = Luau::Parser::parse(source.data(), source.size(), names, allocator);
    if (!parsed.errors.empty()) {
        const auto& error = parsed.errors.front();
        fail(error.getMessage(), error.getLocation().begin.line + 1);
    }
    // A single function literal cannot capture mutable state from earlier rows.
    const auto& body = parsed.root->body;
    const auto* result = body.size == 1 ? body.data[0]->as<Luau::AstStatReturn>() : nullptr;
    auto* function = result && result->list.size == 1 ? result->list.data[0]->as<Luau::AstExprFunction>() : nullptr;
    if (!function || function->args.size != 1 || function->vararg) {
        fail("expected return function(frame) ... end", parsed.root->location.begin.line + 1);
    }
    RuleVisitor visitor;
    function->visit(&visitor);
    parsed.hotcomments.clear();
    Luau::BytecodeBuilder builder;
    Luau::CompileOptions options;
    options.optimizationLevel = 0;
    try {
        Luau::compileOrThrow(builder, parsed, names, options);
    } catch (const Luau::CompileError& error) {
        fail(error.what(), error.getLocation().begin.line + 1);
    }
    return builder.getBytecode();
}

struct Batch {
    std::string_view bytecode;
    std::span<const std::string_view> keys;
    std::span<const double> values;
    std::span<double> results;
    double minimum;
    double maximum;
    Clock::time_point deadline;
    std::size_t memory{};
    std::size_t row{};
    unsigned line{1};
    unsigned interrupts{};
    unsigned total_interrupts{};
    const char* failure{};
    std::optional<double> invalid_result{};
};

void* allocate(void* context, void* old, std::size_t old_size, std::size_t size)
{
    auto& batch = *static_cast<Batch*>(context);
    const auto remaining = batch.memory - (old ? old_size : 0);
    if (size == 0) {
        std::free(old);
        batch.memory = remaining;
        return nullptr;
    }
    auto* updated = size <= memory_limit - remaining ? std::realloc(old, size) : nullptr;
    if (updated) {
        batch.memory = remaining + size;
    } else {
        batch.failure = "Luau memory limit exceeded";
    }
    return updated;
}

void interrupt(lua_State* vm, int gc)
{
    if (gc != -1) {
        return;
    }
    auto& batch = *static_cast<Batch*>(lua_callbacks(vm)->userdata);
    // Luau also interrupts immediately before RETURN, preserving the actual result line.
    lua_Debug info{};
    if (lua_getinfo(vm, 0, "l", &info) && info.currentline > 0) {
        batch.line = info.currentline;
    }
    if (++batch.interrupts > 10000 || ++batch.total_interrupts > 250000 || Clock::now() > batch.deadline) {
        batch.failure = "Luau execution limit exceeded";
        luaL_error(vm, "%s", batch.failure);
    }
}

void install_math(lua_State* vm)
{
    // Keep the global environment closed. In particular, do not open base, string or debug.
    luaopen_math(vm);
    lua_newtable(vm);
    for (const char* name : {"abs", "ceil", "clamp", "cos", "exp", "floor", "fmod", "lerp", "log", "max",
             "min", "pi", "pow", "round", "sign", "sin", "sqrt", "tan"}) {
        lua_rawgetfield(vm, -2, name);
        lua_rawsetfield(vm, -2, name);
    }
    lua_setreadonly(vm, -1, true);
    lua_setglobal(vm, "math");
    lua_pop(vm, 1);
    lua_setreadonly(vm, LUA_GLOBALSINDEX, true);
    lua_setsafeenv(vm, LUA_GLOBALSINDEX, false);
}

int execute(lua_State* vm)
{
    auto& batch = *static_cast<Batch*>(lua_touserdata(vm, 1));
    lua_settop(vm, 0);
    install_math(vm);
    if (luau_load(vm, "@rule.luau", batch.bytecode.data(), batch.bytecode.size(), 0) != LUA_OK) {
        lua_error(vm);
    }
    lua_call(vm, 0, LUA_MULTRET);
    if (lua_gettop(vm) != 1 || !lua_isLfunction(vm, 1)) {
        batch.failure = "expected one rule function";
        return 0;
    }
    for (std::size_t i = 0; i < batch.results.size(); ++i) {
        batch.row = i + 1;
        batch.interrupts = 0;
        lua_pushvalue(vm, 1);
        lua_createtable(vm, 0, static_cast<int>(batch.keys.size()));
        for (std::size_t j = 0; j < batch.keys.size(); ++j) {
            lua_pushlstring(vm, batch.keys[j].data(), batch.keys[j].size());
            lua_pushnumber(vm, batch.values[i * batch.keys.size() + j]);
            lua_rawset(vm, -3);
        }
        lua_setreadonly(vm, -1, true);
        lua_call(vm, 1, LUA_MULTRET);
        if (lua_gettop(vm) != 2 || lua_type(vm, 2) != LUA_TNUMBER) {
            batch.failure = "expected exactly one numeric result";
            return 0;
        }
        const double value = lua_tonumber(vm, 2);
        if (!std::isfinite(value) || value < batch.minimum || value > batch.maximum) {
            batch.invalid_result = value;
            return 0;
        }
        batch.results[i] = value;
        lua_pop(vm, 1);
    }
    return 0;
}

} // namespace

std::vector<double> NumberRule::evaluate(std::string_view source, std::span<const std::string_view> keys,
    std::span<const double> rows, double min_result, double max_result)
{
    const auto deadline = Clock::now() + std::chrono::milliseconds(500);
    validate(source, keys, rows, min_result, max_result);
    const auto code = compile(source);
    std::vector<double> results(rows.size() / keys.size());
    Batch batch{code, keys, rows, results, min_result, max_result, deadline};
    std::unique_ptr<lua_State, decltype(&lua_close)> vm(lua_newstate(allocate, &batch), lua_close);
    if (!vm) {
        fail("could not allocate Luau state");
    }
    lua_callbacks(vm.get())->userdata = &batch;
    lua_callbacks(vm.get())->interrupt = interrupt;
    const int status = lua_cpcall(vm.get(), execute, &batch);
    if (batch.failure) {
        fail(batch.failure, batch.line, batch.row);
    }
    if (status != LUA_OK) {
        const char* message = lua_type(vm.get(), -1) == LUA_TSTRING ? lua_tostring(vm.get(), -1) : nullptr;
        fail(message ? message : "Luau execution failed", batch.line, batch.row);
    }
    if (batch.invalid_result) {
        fail(std::format("non-finite or out-of-range result {}, expected [{}, {}]",
                 *batch.invalid_result, min_result, max_result), batch.line, batch.row);
    }
    return results;
}

} // namespace maha::script
