#pragma once

#include <filesystem>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

namespace maha::modules {

using Json = nlohmann::json;

enum class DocumentKind { module, project, preset, lock, plan };

class ValidationError : public std::runtime_error {
public:
    ValidationError(std::string code, std::string location, std::string message);

    std::string code;
    std::string location;
};

struct CatalogDiagnostic {
    std::string code;
    std::string location;
    std::string message;
};

struct Package {
    Json manifest;
    std::filesystem::path root;
};

struct Catalog {
    std::map<std::string, Package> packages;
    std::vector<CatalogDiagnostic> diagnostics;
};

Catalog load_catalog(const std::filesystem::path& root);
Json read_document(const std::filesystem::path& path, DocumentKind kind);
Json parse_document(std::string_view input, DocumentKind kind, std::string_view source = {});
void validate_document(const Json& document, DocumentKind kind, std::string_view source = {});

} // namespace maha::modules
