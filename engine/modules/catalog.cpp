#include "engine/modules/catalog.hpp"
#include "engine/modules/parameters.hpp"

#include <algorithm>
#include <array>
#include <fstream>
#include <iterator>
#include <regex>
#include <set>
#include <utility>

#include "maha/schema_resources.hpp"

namespace maha::modules {
namespace {

namespace fs = std::filesystem;

std::string source_name(const fs::path& path)
{
    const auto text = path.generic_u8string();
    return std::string(text.begin(), text.end());
}

std::string child_pointer(std::string_view pointer, std::string_view field)
{
    std::string result(pointer);
    result += '/';
    for (const char ch : field) {
        if (ch == '~') result += "~0";
        else if (ch == '/') result += "~1";
        else result += ch;
    }
    return result;
}

[[noreturn]] void fail(std::string_view code, std::string_view source, std::string_view pointer,
                       std::string message)
{
    std::string location(source);
    if (!location.empty()) location += '#';
    location += pointer.empty() ? "/" : pointer;
    throw ValidationError(std::string(code), std::move(location), std::move(message));
}

const Json& schema_for(DocumentKind kind)
{
    static const std::array definitions{
        Json::parse(schema_resources::module),
        Json::parse(schema_resources::project),
        Json::parse(schema_resources::preset),
        Json::parse(schema_resources::lock),
        Json::parse(schema_resources::plan),
        Json::parse(schema_resources::material_variants)
    };
    return definitions.at(static_cast<std::size_t>(kind));
}

bool matches_type(const Json& value, std::string_view type)
{
    if (type == "object") return value.is_object();
    if (type == "array") return value.is_array();
    if (type == "string") return value.is_string();
    if (type == "integer") return value.is_number_integer();
    if (type == "number") return value.is_number();
    if (type == "boolean") return value.is_boolean();
    if (type == "null") return value.is_null();
    throw std::logic_error("Unsupported embedded schema type: " + std::string(type));
}

class ShapeValidator {
public:
    explicit ShapeValidator(std::string_view source) : source_(source) {}

    void check(const Json& value, const Json& shape, const Json& schema, const std::string& pointer) const
    {
        if (const auto ref = shape.find("$ref"); ref != shape.end()) {
            const auto& name = ref->get_ref<const std::string&>();
            if (name.starts_with("#/")) {
                check(value, schema.at(Json::json_pointer(name.substr(1))), schema, pointer);
            } else if (name == schema_for(DocumentKind::project).at("$id").get_ref<const std::string&>()) {
                const auto& referenced = schema_for(DocumentKind::project);
                check(value, referenced, referenced, pointer);
            } else {
                throw std::logic_error("Unsupported embedded schema reference: " + name);
            }
        }

        if (const auto type = shape.find("type"); type != shape.end()) {
            const auto matches = [&value](const Json& candidate) {
                return matches_type(value, candidate.get_ref<const std::string&>());
            };
            if (!(type->is_array() ? std::any_of(type->begin(), type->end(), matches) : matches(*type))) {
                reject(pointer, "expected type " + type->dump());
            }
        }
        if (const auto constant = shape.find("const"); constant != shape.end() && value != *constant) {
            reject(pointer, "expected " + constant->dump());
        }
        if (const auto allowed = shape.find("enum"); allowed != shape.end()
            && std::find(allowed->begin(), allowed->end(), value) == allowed->end()) {
            reject(pointer, "expected one of " + allowed->dump());
        }
        if (value.is_string()) check_string(value.get_ref<const std::string&>(), shape, pointer);
        if (value.is_number()) {
            if (const auto minimum = shape.find("minimum"); minimum != shape.end()) {
                if (value.get<long double>() < minimum->get<long double>()) {
                    reject(pointer, "expected a value at least " + minimum->dump());
                }
            }
        }
        if (value.is_object()) check_object(value, shape, schema, pointer);
        if (value.is_array()) check_array(value, shape, schema, pointer);

        if (const auto parts = shape.find("allOf"); parts != shape.end()) {
            for (const auto& part : *parts) check(value, part, schema, pointer);
        }
        if (const auto condition = shape.find("if"); condition != shape.end()) {
            bool applies = true;
            try {
                check(value, *condition, schema, pointer);
            } catch (const ValidationError&) {
                applies = false;
            }
            if (const auto branch = shape.find(applies ? "then" : "else"); branch != shape.end()) {
                check(value, *branch, schema, pointer);
            }
        }
    }

private:
    [[noreturn]] void reject(std::string_view pointer, std::string issue) const
    {
        fail("E_SCHEMA", source_, pointer, std::move(issue));
    }

    void check_string(const std::string& value, const Json& shape, const std::string& pointer) const
    {
        if (const auto expression = shape.find("pattern"); expression != shape.end()) {
            const std::regex pattern(expression->get_ref<const std::string&>());
            if (!std::regex_search(value, pattern)) reject(pointer, "invalid format");
        }
        if (const auto minimum = shape.find("minLength"); minimum != shape.end()) {
            const auto length = std::count_if(value.begin(), value.end(), [](unsigned char byte) {
                return (byte & 0xc0) != 0x80;
            });
            if (static_cast<std::size_t>(length) < minimum->get<std::size_t>()) {
                reject(pointer, "string is too short");
            }
        }
    }

    void check_object(const Json& value, const Json& shape, const Json& schema,
                      const std::string& pointer) const
    {
        if (const auto required = shape.find("required"); required != shape.end()) {
            for (const auto& entry : *required) {
                const auto& key = entry.get_ref<const std::string&>();
                if (!value.contains(key)) reject(child_pointer(pointer, key), "missing required property");
            }
        }
        const auto keys = shape.find("propertyNames");
        const auto properties = shape.find("properties");
        const auto additional = shape.find("additionalProperties");
        for (auto property = value.begin(); property != value.end(); ++property) {
            const auto location = child_pointer(pointer, property.key());
            if (keys != shape.end()) check(Json(property.key()), *keys, schema, location);
            if (properties != shape.end()) {
                const auto declared = properties->find(property.key());
                if (declared != properties->end()) {
                    check(*property, *declared, schema, location);
                    continue;
                }
            }
            if (additional != shape.end()) {
                if (*additional == false) reject(location, "unexpected property");
                if (additional->is_object()) check(*property, *additional, schema, location);
            }
        }
    }

    void check_array(const Json& value, const Json& shape, const Json& schema,
                     const std::string& pointer) const
    {
        if (const auto minimum = shape.find("minItems"); minimum != shape.end()) {
            if (value.size() < minimum->get<std::size_t>()) reject(pointer, "too few items");
        }
        const auto items = shape.find("items");
        const bool unique = shape.value("uniqueItems", false);
        std::set<Json> seen;
        for (std::size_t index = 0; index < value.size(); ++index) {
            const auto location = child_pointer(pointer, std::to_string(index));
            if (items != shape.end()) check(value[index], *items, schema, location);
            if (unique && !seen.insert(value[index]).second) reject(location, "duplicate item");
        }
    }

    std::string_view source_;
};

std::set<std::string> distinct_names(const Json& items, std::string_view field, std::string_view source,
                                     const std::string& pointer)
{
    std::set<std::string> names;
    for (std::size_t index = 0; index < items.size(); ++index) {
        const auto& name = items[index].at(field).get_ref<const std::string&>();
        if (!names.insert(name).second) {
            fail("E_DUPLICATE_ID", source, child_pointer(child_pointer(pointer, std::to_string(index)), field),
                 "duplicate identifier: " + name);
        }
    }
    return names;
}

void check_field_owners(Catalog& catalog)
{
    // Overrides survive provider switches, so two packages cannot acquire the same
    // key just because they happen not to be selected at the same time.
    std::map<std::string, std::vector<std::string>> owners;
    for (const auto& [id, package] : catalog.packages) {
        const auto* fields = runtime_fields(package.manifest);
        if (!fields) continue;
        for (const auto& [key, field] : fields->items())
            owners[key].push_back(id);
    }
    std::set<std::string> conflicts;
    for (const auto& [key, packages] : owners) {
        if (packages.size() < 2) continue;
        for (const auto& id : packages) {
            const auto source = source_name(catalog.packages.at(id).root / "module.json");
            catalog.diagnostics.push_back({"E_DUPLICATE_ID", source + "#/editor/fields/" + key,
                                           "Multiple runtime modules declare the same setting: " + key});
            conflicts.insert(id);
        }
    }
    for (const auto& id : conflicts) catalog.packages.erase(id);
}

void check_lock(const Json& document, std::string_view source)
{
    const auto& modules = document.at("modules");
    const auto installed = distinct_names(modules, "id", source, "/modules");
    const auto& order = document.at("activation_order");
    if (order.size() != modules.size()) {
        fail("E_LOCK_ORDER", source, "/activation_order", "must contain every locked module");
    }
    const bool built = document.at("status") == "built";
    for (std::size_t index = 0; index < order.size(); ++index) {
        const auto& module = modules[index];
        if (module.at("id") != order[index]) {
            fail("E_LOCK_ORDER", source, child_pointer("/activation_order", std::to_string(index)),
                 "activation order must match locked module order");
        }
        const bool needs_build_id = built && module.at("kind") == "native";
        if (module.at("native_build_id").is_null() == needs_build_id) {
            fail("E_LOCK_BUILD", source, child_pointer(child_pointer("/modules", std::to_string(index)),
                 "native_build_id"), "inconsistent native build metadata");
        }
    }
    if (built == document.at("engine_build_id").is_null()
        || built == document.at("toolchain_lock_hash").is_null()) {
        fail("E_LOCK_BUILD", source, "/status", "inconsistent engine build metadata");
    }
    for (const auto& [slot, binding] : document.at("bindings").items()) {
        if (!installed.contains(binding.at("provider").get_ref<const std::string&>())) {
            fail("E_LOCK_BINDING", source, child_pointer(child_pointer("/bindings", slot), "provider"),
                 "provider is not in the module lock");
        }
    }
}

void check_plan(const Json& document, std::string_view source)
{
    const auto& candidate = document.at("candidate");
    distinct_names(candidate.at("modules"), "id", source, "/candidate/modules");
    distinct_names(document.at("binding_changes"), "slot", source, "/binding_changes");
    if (candidate.at("preset").at("id") != document.at("target_profile")) {
        fail("E_PLAN_PROFILE", source, "/target_profile", "target profile must match the candidate preset");
    }
}

struct ParseFrame {
    std::string pointer;
    bool object;
    std::set<std::string> names;
    std::string current_key;
    std::size_t next_index = 0;
};

Json read_json(std::string_view input, std::string_view source)
{
    if (input.find('\0') != std::string_view::npos) {
        fail("E_JSON", source, "", "unexpected zero byte in JSON input");
    }
    std::vector<ParseFrame> stack;
    const auto track_keys = [&stack, source](int, Json::parse_event_t event, Json& value) {
        using Event = Json::parse_event_t;
        switch (event) {
        case Event::object_start:
        case Event::array_start: {
            std::string pointer;
            if (!stack.empty()) {
                auto& parent = stack.back();
                pointer = child_pointer(parent.pointer, parent.object ? parent.current_key
                                                                      : std::to_string(parent.next_index++));
            }
            stack.push_back(ParseFrame{std::move(pointer), event == Event::object_start, {}, {}, 0});
            break;
        }
        case Event::key: {
            auto& frame = stack.back();
            frame.current_key = value.get_ref<const std::string&>();
            if (!frame.names.insert(frame.current_key).second) {
                fail("E_DUPLICATE_KEY", source, child_pointer(frame.pointer, frame.current_key), "duplicate JSON key");
            }
            break;
        }
        case Event::object_end:
        case Event::array_end:
            stack.pop_back();
            break;
        case Event::value:
            if (!stack.empty() && !stack.back().object && !value.is_structured()) ++stack.back().next_index;
            break;
        }
        return true;
    };
    try {
        return Json::parse(input, track_keys);
    } catch (const Json::exception& error) {
        fail("E_JSON", source, "", error.what());
    }
}

}

ValidationError::ValidationError(std::string diagnostic_code, std::string diagnostic_location, std::string message)
    : std::runtime_error(diagnostic_location + ": " + message),
      code(std::move(diagnostic_code)), location(std::move(diagnostic_location))
{
}

void validate_document(const Json& document, DocumentKind kind, std::string_view source)
{
    if (document.is_object() && document.contains("schema_version")) {
        const auto& version = document.at("schema_version");
        if (!version.is_number_integer() || version != 1) {
            fail("E_SCHEMA_VERSION", source, "/schema_version", "unsupported schema major; expected 1");
        }
    }
    const auto& schema = schema_for(kind);
    ShapeValidator(source).check(document, schema, schema, "");

    switch (kind) {
    case DocumentKind::module:
        distinct_names(document.at("dependencies"), "id", source, "/dependencies");
        validate_editor_metadata(document, source);
        break;
    case DocumentKind::project:
    case DocumentKind::preset:
        distinct_names(document.at("modules"), "id", source, "/modules");
        break;
    case DocumentKind::lock:
        check_lock(document, source);
        break;
    case DocumentKind::plan:
        check_plan(document, source);
        break;
    case DocumentKind::material_variants:
        break;
    }
}

Json read_document(const fs::path& path, DocumentKind kind)
{
    const auto source = source_name(path);
    std::ifstream stream(path, std::ios::binary);
    if (!stream) fail("E_CATALOG_IO", source, "", "cannot open document");
    const std::string input{std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
    if (stream.bad()) fail("E_CATALOG_IO", source, "", "cannot read document");
    return parse_document(input, kind, source);
}

Json parse_document(std::string_view input, DocumentKind kind, std::string_view source)
{
    auto document = read_json(input, source);
    validate_document(document, kind, source);
    return document;
}

Catalog load_catalog(const fs::path& root)
{
    std::vector<fs::directory_entry> entries;
    fs::path base;
    try {
        base = fs::canonical(root);
        for (const auto& entry : fs::directory_iterator(base)) entries.push_back(entry);
    } catch (const fs::filesystem_error& error) {
        fail("E_CATALOG_IO", source_name(root), "", error.code().message());
    }
    std::sort(entries.begin(), entries.end());

    Catalog catalog;
    std::map<std::string, fs::path> first_manifest;
    for (const auto& entry : entries) {
        const auto manifest = entry.path() / "module.json";
        try {
            if (!entry.is_directory()) continue;
            if (fs::canonical(entry.path()).parent_path() != base || entry.is_symlink()) {
                fail("E_PACKAGE_PATH", source_name(manifest), "", "package directory must stay inside the catalog");
            }
            if (!fs::is_regular_file(manifest) || fs::is_symlink(manifest)) {
                fail("E_PACKAGE_PATH", source_name(manifest), "", "expected a regular package manifest");
            }
            auto document = read_document(manifest, DocumentKind::module);
            const auto id = document.at("id").get<std::string>();
            const auto [original, inserted] = first_manifest.try_emplace(id, manifest);
            if (!inserted) {
                if (catalog.packages.erase(id) != 0) {
                    catalog.diagnostics.push_back({"E_DUPLICATE_ID", source_name(original->second) + "#/id",
                                                   "duplicate module identifier: " + id});
                }
                fail("E_DUPLICATE_ID", source_name(manifest), "/id",
                     "duplicate module identifier " + id + " also declared at " + source_name(original->second));
            }
            if (!document.contains("implementation_status")) document["implementation_status"] = "planned";
            catalog.packages.emplace(id, Package{std::move(document), entry.path()});
        } catch (const ValidationError& error) {
            catalog.diagnostics.push_back({error.code, error.location, error.what()});
        } catch (const fs::filesystem_error& error) {
            catalog.diagnostics.push_back({"E_CATALOG_IO", source_name(manifest), error.code().message()});
        }
    }
    check_field_owners(catalog);
    return catalog;
}

}
