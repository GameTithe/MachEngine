#include "engine/modules/resolver.hpp"
#include "engine/modules/parameters.hpp"
#include "engine/modules/player_profile.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <fstream>
#include <limits>
#include <set>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <bcrypt.h>

namespace maha::modules {
namespace {

constexpr int engine_api = 1;

std::string utf8_path(const std::filesystem::path& path)
{
    const auto bytes = path.generic_u8string();
    return {bytes.begin(), bytes.end()};
}

void check_crypto(NTSTATUS status)
{
    if (status < 0) {
        throw ValidationError("E_HASH", "sha256", "Windows SHA-256 failed with status " + std::to_string(status));
    }
}

class Sha256 {
public:
    Sha256()
    {
        check_crypto(BCryptOpenAlgorithmProvider(&algorithm_, BCRYPT_SHA256_ALGORITHM, nullptr, 0));
        const NTSTATUS status = BCryptCreateHash(algorithm_, &hash_, nullptr, 0, nullptr, 0, 0);
        if (status < 0) {
            BCryptCloseAlgorithmProvider(algorithm_, 0);
            check_crypto(status);
        }
    }

    ~Sha256()
    {
        BCryptDestroyHash(hash_);
        BCryptCloseAlgorithmProvider(algorithm_, 0);
    }

    Sha256(const Sha256&) = delete;
    Sha256& operator=(const Sha256&) = delete;

    void append(std::string_view bytes)
    {
        while (!bytes.empty()) {
            const auto count = static_cast<ULONG>(std::min(bytes.size(), static_cast<std::size_t>(std::numeric_limits<ULONG>::max())));
            auto* data = const_cast<PUCHAR>(reinterpret_cast<const UCHAR*>(bytes.data()));
            check_crypto(BCryptHashData(hash_, data, count, 0));
            bytes.remove_prefix(count);
        }
    }

    void append_size(std::uint64_t size)
    {
        std::array<char, 8> bytes{};
        for (auto it = bytes.rbegin(); it != bytes.rend(); ++it) {
            *it = static_cast<char>(size & 0xff);
            size >>= 8;
        }
        append({bytes.data(), bytes.size()});
    }

    std::string finish()
    {
        std::array<UCHAR, 32> digest{};
        check_crypto(BCryptFinishHash(hash_, digest.data(), static_cast<ULONG>(digest.size()), 0));
        constexpr std::string_view digits = "0123456789abcdef";
        std::string result;
        result.reserve(digest.size() * 2);
        for (const auto value : digest) {
            result.push_back(digits[value >> 4]);
            result.push_back(digits[value & 0x0f]);
        }
        return result;
    }

private:
    BCRYPT_ALG_HANDLE algorithm_{};
    BCRYPT_HASH_HANDLE hash_{};
};

void reject_link(const std::filesystem::path& path)
{
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        throw ValidationError("E_PACKAGE_CONTENT", utf8_path(path), "Package entry is inaccessible or redirects outside its path");
    }
}

void append_file(Sha256& hash, const std::filesystem::path& file, std::uintmax_t size)
{
    std::ifstream input(file, std::ios::binary);
    std::array<char, 65536> buffer;
    std::uintmax_t bytes_read = 0;
    while (input.read(buffer.data(), static_cast<std::streamsize>(buffer.size())) || input.gcount() > 0) {
        const auto length = static_cast<std::size_t>(input.gcount());
        hash.append({buffer.data(), length});
        bytes_read += length;
    }
    if (!input.eof() || input.bad() || bytes_read != size)
        throw ValidationError("E_PACKAGE_CONTENT", utf8_path(file), "Cannot read package file consistently");
}

std::string package_digest(const std::filesystem::path& root)
{
    try {
        reject_link(root);
        std::map<std::string, std::filesystem::path> files;
        for (const auto& entry : std::filesystem::recursive_directory_iterator(root)) {
            reject_link(entry.path());
            if (entry.is_regular_file()) {
                files.emplace(utf8_path(entry.path().lexically_relative(root)), entry.path());
            } else if (!entry.is_directory()) {
                throw ValidationError("E_PACKAGE_CONTENT", utf8_path(entry.path()), "Unsupported package entry");
            }
        }
        if (!files.contains("module.json")) {
            throw ValidationError("E_PACKAGE_CONTENT", utf8_path(root), "Package has no module.json");
        }

        Sha256 hash;
        hash.append("maha-package-v1");
        hash.append_size(files.size());
        for (const auto& [relative, file] : files) {
            const auto size = std::filesystem::file_size(file);
            hash.append_size(relative.size());
            hash.append(relative);
            hash.append_size(size);
            append_file(hash, file, size);
        }
        return hash.finish();
    } catch (const std::filesystem::filesystem_error& error) {
        throw ValidationError("E_PACKAGE_CONTENT", utf8_path(root), error.what());
    }
}

struct BindingContract {
    std::string_view slot;
    std::string_view capability;
    std::string_view instance_scope;
};

constexpr std::array binding_contracts{
    BindingContract{"camera.primary", "camera.strategy", "view"},
    BindingContract{"control.player", "control.intent", "player"},
    BindingContract{"aim.player", "aim.query", "player"},
    BindingContract{"movement.player", "movement.intent", "player"},
    BindingContract{"render.style", "render.style", "project"},
    BindingContract{"rules.main", "rules.main", "world"},
};

constexpr std::array camera_bindings{
    CameraBindings{"maha.camera.first_person", "maha.control.look", "maha.aim.camera_ray"},
    CameraBindings{"maha.camera.third_person", "maha.control.orbit", "maha.aim.camera_ray"},
    CameraBindings{"maha.camera.top_down", "maha.control.top_down", "maha.aim.cursor_ground"},
};

bool provides(const Json& manifest, std::string_view capability, std::uint64_t version)
{
    return std::ranges::any_of(manifest.at("provides"), [&](const Json& entry) {
        return entry.at("contract").get_ref<const std::string&>() == capability && entry.at("version").get<std::uint64_t>() == version;
    });
}

std::string path_label(const std::vector<std::string>& path, std::string_view tail = {})
{
    std::string result;
    for (const auto& id : path) {
        if (!result.empty()) {
            result += " -> ";
        }
        result += id;
    }
    if (!tail.empty()) {
        result += " -> ";
        result += tail;
    }
    return result;
}

struct Node {
    const Package* package;
    std::vector<std::string> path;
    std::set<std::string> dependencies;
    std::set<std::string> reasons;
};

class Resolver {
public:
    Resolver(const Catalog& catalog, const Json& project)
        : catalog_(catalog), project_(project), target_(project.at("target")), profile_(project.at("preset").at("id"))
    {
    }

    Json run(bool graph_only = false)
    {
        std::map<std::string, std::string> selected;
        for (const auto& selection : project_.at("modules")) {
            const auto id = selection.at("id").get<std::string>();
            if (!selected.emplace(id, selection.at("version").get<std::string>()).second) {
                throw ValidationError("E_VERSION_CONFLICT", id, "Project selects the same module more than once");
            }
        }
        for (const auto& [id, version] : selected) {
            collect(id, version, {}, "project selection");
        }
        validate_bindings();
        for (auto& [id, node] : nodes_) {
            const auto& manifest = node.package->manifest;
            for (const auto& conflict : manifest.at("conflicts")) {
                const auto other = conflict.get<std::string>();
                if (nodes_.contains(other)) {
                    throw ValidationError("E_MODULE_CONFLICT", path_label(node.path, other), "Selected modules conflict");
                }
            }
            for (const auto& requirement : manifest.at("requires")) {
                const auto contract = requirement.at("contract").get<std::string>();
                const auto version = requirement.at("version").get<std::uint64_t>();
                const auto provider = select_provider(node, contract, version);
                if (!provider.empty()) {
                    add_edge(node, provider, "capability " + contract + " for " + id);
                }
            }
        }

        std::set<std::string> visited;
        std::vector<std::string> path;
        std::vector<std::string> order;
        for (const auto& [id, version] : selected) {
            visit(id, visited, path, order);
        }

        if (is_action_profile(profile_)) (void)detail::parameter_values(catalog_, project_, order);
        if (graph_only) return order;
        Json modules = Json::array();
        Json packages = Json::object();
        for (const auto& id : order) {
            const auto& node = nodes_.at(id);
            const auto& manifest = node.package->manifest;
            const auto digest = package_digest(node.package->root);
            modules.push_back({{"id", id}, {"version", manifest.at("version")}, {"kind", manifest.at("kind")},
                {"content_sha256", digest}, {"native_build_id", nullptr}, {"selection_reasons", node.reasons}});
            packages[id] = {{"manifest", manifest}, {"content_sha256", digest}};
        }

        Json normalized = project_;
        normalized["modules"] = Json::array();
        for (const auto& [id, version] : selected) {
            normalized["modules"].push_back({{"id", id}, {"version", version}});
        }
        const Json input{{"project", normalized}, {"packages", packages}, {"engine_api", engine_api}, {"bindings", bindings_}};
        return {{"schema_version", 1}, {"status", "not_built"}, {"engine_api", engine_api},
            {"engine_build_id", nullptr}, {"toolchain_lock_hash", nullptr}, {"luau_revision", nullptr},
            {"project_profile", profile_}, {"target", target_}, {"input_sha256", sha256(input.dump())},
            {"activation_order", order}, {"modules", modules}, {"bindings", bindings_}};
    }

private:
    void collect(const std::string& id, const std::string& version, std::vector<std::string> path, const std::string& reason)
    {
        path.push_back(id);
        const auto package = catalog_.packages.find(id);
        if (package == catalog_.packages.end()) {
            throw ValidationError("E_MISSING_MODULE", path_label(path), "Missing package " + id + "@" + version);
        }
        const auto& manifest = package->second.manifest;
        if (manifest.at("version") != version) {
            throw ValidationError("E_VERSION_CONFLICT", path_label(path), "Expected version " + version + ", found " + manifest.at("version").get<std::string>());
        }
        const auto status = manifest.value("implementation_status", "planned");
        if (status != "implemented" && status != "validated") {
            throw ValidationError("E_MODULE_UNAVAILABLE", path_label(path), "Package implementation status is " + status);
        }
        if (manifest.at("engine_api") != engine_api || !std::ranges::any_of(manifest.at("platforms"),
                [&](const Json& platform) { return platform == target_; })) {
            throw ValidationError("E_MODULE_COMPATIBILITY", path_label(path), "Package does not support engine API " + std::to_string(engine_api) + " on " + target_);
        }
        auto [it, inserted] = nodes_.try_emplace(id, Node{&package->second, path, {}, {}});
        it->second.reasons.insert(reason);
        if (!inserted) {
            return;
        }
        std::map<std::string, std::string> dependencies;
        for (const auto& dependency : manifest.at("dependencies")) {
            const auto name = dependency.at("id").get<std::string>();
            if (!dependencies.emplace(name, dependency.at("version").get<std::string>()).second) {
                throw ValidationError("E_VERSION_CONFLICT", path_label(path, name), "Package repeats a dependency");
            }
        }
        for (const auto& [name, pin] : dependencies) {
            const auto dependency_reason = "dependency of " + id;
            collect(name, pin, path, dependency_reason);
            add_edge(it->second, name, dependency_reason);
        }
    }

    void add_edge(Node& consumer, const std::string& provider, const std::string& reason)
    {
        auto& dependency = nodes_.at(provider);
        if (consumer.package->manifest.at("scope") == "runtime" && dependency.package->manifest.at("scope") == "development") {
            throw ValidationError("E_SCOPE_CONFLICT", path_label(consumer.path, provider), "A runtime module cannot depend on a development module");
        }
        consumer.dependencies.insert(provider);
        dependency.reasons.insert(reason);
    }

    void validate_bindings()
    {
        const auto& definitions = project_.at("bindings");
        for (const auto& [slot, value] : definitions.items()) {
            const auto contract = std::ranges::find(binding_contracts, slot, &BindingContract::slot);
            const auto provider = value.get<std::string>();
            const auto node = nodes_.find(provider);
            const auto location = "/bindings/" + slot;
            if (contract == binding_contracts.end() || node == nodes_.end()) {
                throw ValidationError("E_BINDING", location, "Unknown slot or provider outside the selected module closure: " + provider);
            }
            const auto& manifest = node->second.package->manifest;
            if (manifest.at("scope") != "runtime" || !provides(manifest, contract->capability, 1)) {
                throw ValidationError("E_BINDING", location, "Provider " + provider + " must implement runtime capability " + std::string(contract->capability) + "@1");
            }
            node->second.reasons.insert("binding " + slot + " (" + std::string(contract->instance_scope) + ")");
            bindings_[slot] = {{"provider", provider}, {"contract", contract->capability},
                {"contract_version", 1}, {"instance_scope", contract->instance_scope}};
        }
        if (const auto camera = camera_binding_requirements(definitions.value("camera.primary", ""))) {
            if (definitions.value("control.player", "") != camera->control) {
                throw ValidationError("E_CAMERA_BINDING", "/bindings/control.player",
                    std::string(camera->camera) + " requires " + std::string(camera->control));
            }
            if (definitions.contains("aim.player") && definitions.at("aim.player").get_ref<const std::string&>() != camera->aim) {
                throw ValidationError("E_CAMERA_BINDING", "/bindings/aim.player",
                    std::string(camera->camera) + " requires " + std::string(camera->aim) + " when aim is bound");
            }
        }
        if (profile_.starts_with("action.")) {
            for (const auto& contract : binding_contracts) {
                if (!bindings_.contains(contract.slot)) {
                    throw ValidationError("E_BINDING", "/bindings/" + std::string(contract.slot), "Action profile requires this binding");
                }
            }
            if (project_.at("settings").contains("character_presentation") && !nodes_.contains("maha.presentation.character")) {
                throw ValidationError("E_MODULE_REFERENCED", "/settings/character_presentation",
                    "The scene still uses maha.presentation.character. Migrate the head sections before removing the provider.");
            }
        }
    }

    std::string select_provider(const Node& consumer, const std::string& contract, std::uint64_t version) const
    {
        const auto requirement = contract + "@" + std::to_string(version);
        for (const auto& binding : bindings_) {
            if (binding.at("contract") == contract && binding.at("contract_version") == version) {
                return binding.at("provider").get<std::string>();
            }
        }

        std::vector<std::string> candidates;
        std::vector<std::string> wrong_scope;
        for (const auto& [id, node] : nodes_) {
            const auto& manifest = node.package->manifest;
            if (provides(manifest, contract, version)) {
                const bool scope_conflict = consumer.package->manifest.at("scope") == "runtime" && manifest.at("scope") == "development";
                (scope_conflict ? wrong_scope : candidates).push_back(id);
            }
        }
        const bool platform_builtin = contract == "platform.window" && version == 1 && target_ == "windows-x64";
        if (platform_builtin) {
            candidates.emplace_back("builtin:platform.window");
        }
        if (candidates.size() == 1) {
            return platform_builtin ? std::string{} : candidates.front();
        }
        if (candidates.empty()) {
            if (!wrong_scope.empty()) {
                throw ValidationError("E_SCOPE_CONFLICT", path_label(consumer.path, requirement), "Only development providers: " + path_label(wrong_scope));
            }
            throw ValidationError("E_MISSING_CAPABILITY", path_label(consumer.path, requirement), "No selected provider implements " + requirement);
        }
        throw ValidationError("E_AMBIGUOUS_PROVIDER", path_label(consumer.path, requirement), "Multiple providers for " + requirement + ": " + path_label(candidates));
    }

    void visit(const std::string& id, std::set<std::string>& visited, std::vector<std::string>& path, std::vector<std::string>& order) const
    {
        if (std::ranges::find(path, id) != path.end()) {
            throw ValidationError("E_MODULE_CYCLE", path_label(path, id), "Module activation has a dependency cycle");
        }
        if (visited.contains(id)) {
            return;
        }
        path.push_back(id);
        for (const auto& dependency : nodes_.at(id).dependencies) {
            visit(dependency, visited, path, order);
        }
        path.pop_back();
        visited.insert(id);
        order.push_back(id);
    }

    const Catalog& catalog_;
    const Json& project_;
    std::string target_;
    std::string profile_;
    std::map<std::string, Node> nodes_;
    Json bindings_ = Json::object();
};

[[noreturn]] void file_error(const std::filesystem::path& path, const std::string& action, DWORD error)
{
    throw ValidationError("E_FILE_WRITE", utf8_path(path), action + " failed with Windows error " + std::to_string(error));
}

} // namespace

std::optional<CameraBindings> camera_binding_requirements(std::string_view provider)
{
    const auto camera = std::ranges::find(camera_bindings, provider, &CameraBindings::camera);
    if (camera == camera_bindings.end()) return std::nullopt;
    return *camera;
}

Json resolve(const Catalog& catalog, const Json& project)
{
    validate_document(project, DocumentKind::project, "project.maha.json");
    return Resolver(catalog, project).run();
}

Json activation_order(const Catalog& catalog, const Json& project)
{
    validate_document(project, DocumentKind::project, "project.maha.json");
    return Resolver(catalog, project).run(true);
}

Json module_parameters(const Catalog& catalog, const Json& project, const Json& order)
{
    auto fields = detail::parameter_values(catalog, project, order);
    for (auto& field : fields) {
        if (field.at("type") != "module" || !field.at("enabled").get<bool>()) continue;
        const auto& owner = field.at("owner").get_ref<const std::string&>();
        const auto enabled = !field.at("value").get<bool>();
        try {
            const auto candidate = module_selection(catalog, project, owner, enabled);
            // Probe the real graph without hashing source trees or probing selectors recursively.
            const auto proposed = Resolver(catalog, candidate).run(true);
            if ((std::find(proposed.begin(), proposed.end(), owner) != proposed.end()) != enabled)
                throw ValidationError("E_MODULE_REFERENCED", owner, "This module is required by another module");
        } catch (const ValidationError& error) {
            field["enabled"] = false;
            field["reason"] = error.what();
        }
    }
    return fields;
}

std::string sha256(std::string_view bytes)
{
    Sha256 hash;
    hash.append(bytes);
    return hash.finish();
}

std::string sha256_file(const std::filesystem::path& file)
{
    reject_link(file);
    std::error_code error;
    const auto size = std::filesystem::file_size(file, error);
    if (error) throw ValidationError("E_PACKAGE_CONTENT", utf8_path(file), "Cannot read package file size");
    Sha256 hash;
    append_file(hash, file, size);
    return hash.finish();
}

static void write_atomically(const std::filesystem::path& path, std::string_view remaining, DWORD flags)
{
    static std::atomic_uint64_t sequence{0};
    auto temporary = path;
    HANDLE file = INVALID_HANDLE_VALUE;
    for (;;) {
        temporary = path;
        temporary += L".tmp." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(sequence++);
        file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            break;
        }
        const DWORD error = GetLastError();
        if (error != ERROR_FILE_EXISTS && error != ERROR_ALREADY_EXISTS) {
            file_error(path, "Creating staging file", error);
        }
    }

    try {
        while (!remaining.empty()) {
            const auto count = static_cast<DWORD>(std::min(remaining.size(), static_cast<std::size_t>(65536)));
            DWORD written = 0;
            if (!WriteFile(file, remaining.data(), count, &written, nullptr)) {
                file_error(path, "Writing staging file", GetLastError());
            }
            if (written == 0) {
                file_error(path, "Writing staging file", ERROR_WRITE_FAULT);
            }
            remaining.remove_prefix(written);
        }
        if (!FlushFileBuffers(file)) {
            file_error(path, "Flushing staging file", GetLastError());
        }
        CloseHandle(file);
        file = INVALID_HANDLE_VALUE;
        if (!MoveFileExW(temporary.c_str(), path.c_str(), flags | MOVEFILE_WRITE_THROUGH)) {
            file_error(path, "Publishing file", GetLastError());
        }
    } catch (...) {
        if (file != INVALID_HANDLE_VALUE) {
            CloseHandle(file);
        }
        DeleteFileW(temporary.c_str());
        throw;
    }
}

void replace_file_atomically(const std::filesystem::path& path, std::string_view bytes)
{
    write_atomically(path, bytes, MOVEFILE_REPLACE_EXISTING);
}

void create_file_atomically(const std::filesystem::path& path, std::string_view bytes)
{
    write_atomically(path, bytes, 0);
}

void publish_path_no_replace(const std::filesystem::path& source, const std::filesystem::path& destination)
{
    if (!MoveFileExW(source.c_str(), destination.c_str(), MOVEFILE_WRITE_THROUGH)) {
        file_error(destination, "Publishing path", GetLastError());
    }
}

void write_lock(const std::filesystem::path& path, const Json& lock)
{
    validate_document(lock, DocumentKind::lock, utf8_path(path));
    replace_file_atomically(path, lock.dump(2) + '\n');
}

} // namespace maha::modules
