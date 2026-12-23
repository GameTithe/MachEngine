#pragma once

#include "engine/modules/catalog.hpp"

#include <functional>

namespace maha::studio {

// Codecs operate on detached JSON only. Throw on invalid data, never write files.
class ProjectSections {
public:
    using Json = modules::Json;
    struct Codec {
        unsigned version;
        std::function<void(const Json&)> validate;
        std::function<Json(unsigned, const Json&)> upgrade{};
    };

    void add(std::string id, Codec codec);
    Json load(const Json& settings) const;
    void set(Json& settings, const std::string& id, const Json& data) const;

private:
    std::map<std::string, Codec> codecs_;
};

const ProjectSections& project_sections();

}
