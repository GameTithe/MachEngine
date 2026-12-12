
#include "engine/script/detail/analysis.hpp"

#include <Luau/Ast.h>
#include <Luau/BuiltinDefinitions.h>
#include <Luau/ConfigResolver.h>
#include <Luau/Error.h>
#include <Luau/FileResolver.h>
#include <Luau/Frontend.h>
#include <Luau/Module.h>
#include <Luau/Scope.h>

#include <algorithm>
#include <map>
#include <set>

namespace maha::script::detail {
namespace {

using Sources = std::map<std::string, const ModuleSource*, std::less<>>;

std::string location(const ModuleSource& source, const Luau::Location& range)
{
    const auto& file = source.path.empty() ? source.name : source.path;
    return file + ":" + std::to_string(range.begin.line + 1) + ":" + std::to_string(range.begin.column + 1);
}

bool permitted(const ModuleSource& context, std::string_view target)
{
    return std::ranges::find(context.imports, target) != context.imports.end();
}

class SourceFiles : public Luau::FileResolver {
public:
    explicit SourceFiles(const Sources& sources) : sources_(sources) {}

    std::optional<Luau::SourceCode> readSource(const Luau::ModuleName& name) override
    {
        auto module = sources_.find(name);
        if (module == sources_.end()) {
            return std::nullopt;
        }
        return Luau::SourceCode{module->second->source, Luau::SourceCode::Module};
    }

    std::optional<Luau::ModuleInfo> resolveModule(
        const Luau::ModuleInfo* context, Luau::AstExpr* expr, const Luau::TypeCheckLimits&) override
    {
        auto* literal = expr->as<Luau::AstExprConstantString>();
        if (!context || !literal) {
            return std::nullopt;
        }
        const std::string_view name(literal->value.data, literal->value.size);
        const auto owner = sources_.find(context->name);
        if (owner == sources_.end() || !permitted(*owner->second, name) || !sources_.contains(name)) {
            return std::nullopt;
        }
        return Luau::ModuleInfo{std::string(name)};
    }

private:
    const Sources& sources_;
};

class ImportCheck : public Luau::AstVisitor {
public:
    explicit ImportCheck(const ModuleSource& source) : source_(source) {}
    std::optional<kernel::Diagnostic> error;

    bool visit(Luau::AstExprCall* call) override
    {
        if (error) {
            return false;
        }
        const auto* global = call->func->as<Luau::AstExprGlobal>();
        if (!global || global->name != "require") {
            return true;
        }
        const auto* argument = call->args.size == 1
            ? call->args.data[0]->as<Luau::AstExprConstantString>() : nullptr;
        if (!argument || !permitted(source_, std::string_view(argument->value.data, argument->value.size))) {
            error = kernel::Diagnostic{"E_SCRIPT_IMPORT", "require expects a declared module name",
                location(source_, call->location)};
            return false;
        }
        return true;
    }

private:
    const ModuleSource& source_;
};

kernel::Result<void> visit_dependencies(const ModuleSource& module, const Sources& sources,
    std::set<std::string>& visiting, std::set<std::string>& visited, std::vector<const ModuleSource*>& ordered)
{
    if (visited.contains(module.name)) {
        return {};
    }
    if (!visiting.insert(module.name).second) {
        return std::unexpected(kernel::Diagnostic{"E_SCRIPT_IMPORT", "Script import cycle", module.name});
    }
    for (const auto& dependency : module.imports) {
        const auto found = sources.find(dependency);
        if (found == sources.end()) {
            return std::unexpected(kernel::Diagnostic{"E_SCRIPT_IMPORT", "Missing declared module " + dependency, module.name});
        }
        if (auto result = visit_dependencies(*found->second, sources, visiting, visited, ordered); !result) {
            return result;
        }
    }
    visiting.erase(module.name);
    visited.insert(module.name);
    ordered.push_back(&module);
    return {};
}

std::string_view directive(std::string_view source)
{
    const auto start = source.find_first_not_of(" \t\r\n");
    if (start == std::string_view::npos) {
        return {};
    }
    source.remove_prefix(start);
    return source.substr(0, source.find_first_of("\r\n"));
}

}

kernel::Result<std::vector<const ModuleSource*>> check_sources(
    std::span<const ModuleSource> modules, const ApiSurface& surface)
{
    constexpr std::size_t source_budget = 256 * 1024;
    Sources sources;
    if (modules.size() > 64) {
        return std::unexpected(kernel::Diagnostic{"E_SCRIPT_LIMIT", "Too many script modules", ""});
    }
    for (const auto& module : modules) {
        if (module.name.empty() || !sources.emplace(module.name, &module).second) {
            return std::unexpected(kernel::Diagnostic{"E_SCRIPT_IMPORT", "Missing or duplicate module name", module.name});
        }
        if (module.source.size() > source_budget) {
            return std::unexpected(kernel::Diagnostic{"E_SCRIPT_LIMIT", "Module source exceeds the analysis limit", module.path});
        }
        if (directive(module.source) != "--!strict") {
            return std::unexpected(kernel::Diagnostic{"E_SCRIPT_TYPE", "Script must begin with --!strict", module.path});
        }
    }

    std::set<std::string> visiting;
    std::set<std::string> visited;
    std::vector<const ModuleSource*> ordered;
    for (const auto& module : modules) {
        if (auto result = visit_dependencies(module, sources, visiting, visited, ordered); !result) {
            return std::unexpected(std::move(result.error()));
        }
    }

    SourceFiles files(sources);
    Luau::NullConfigResolver config;
    config.defaultConfig.mode = Luau::Mode::Strict;
    Luau::FrontendOptions options;
    options.moduleTimeLimitSec = 2;
    Luau::Frontend frontend(Luau::SolverMode::New, &files, &config, options);
    Luau::registerBuiltinGlobals(frontend, frontend.globals);
    for (const auto* removed : {"getfenv", "setfenv", "loadstring", "print", "warn"}) {
        frontend.globals.globalScope->bindings.erase(frontend.globals.globalNames.names->getOrAdd(removed));
    }
    const auto definitions = frontend.loadDefinitionFile(
        frontend.globals, frontend.globals.globalScope, surface.declarations, "@maha", false);
    if (!definitions.success) {
        return std::unexpected(kernel::Diagnostic{"E_SCRIPT_API", "Cannot load generated native declarations", "@maha"});
    }
    Luau::freeze(frontend.globals.globalTypes);

    for (const auto* module : ordered) {
        frontend.parse(module->name);
        if (const auto* source = frontend.getSourceModule(module->name); source && source->root) {
            ImportCheck visitor{*module};
            source->root->visit(&visitor);
            if (visitor.error) {
                return std::unexpected(std::move(*visitor.error));
            }
        }
        const auto checked = frontend.check(module->name);
        if (!checked.timeoutHits.empty()) {
            return std::unexpected(kernel::Diagnostic{"E_SCRIPT_LIMIT", "Script analysis timed out", checked.timeoutHits.front()});
        }
        if (!checked.errors.empty()) {
            const auto& error = checked.errors.front();
            const auto found = sources.find(error.moduleName);
            const auto& source = found == sources.end() ? *module : *found->second;
            return std::unexpected(kernel::Diagnostic{"E_SCRIPT_TYPE", Luau::toString(error), location(source, error.location)});
        }
    }
    return ordered;
}

}
