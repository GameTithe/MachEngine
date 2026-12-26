#pragma once

#include "document.hpp"
#include <functional>
#include <memory>

namespace maha::studio {
class ModelPreview;
struct Theme;

class AssetUi final {
public:
    static constexpr const char* drag_type = "MACH_MODEL_UUID";
    using Submit = std::function<void(Json)>;

    AssetUi();
    ~AssetUi();
    void draw(Theme& theme, void* window, const fs::path& project, const Json& snapshot,
              bool can_edit, bool pending, const Submit& submit, ModelPreview& preview, bool saved = true);
    Json state(bool visible = true) const;
    const Json& controls() const;
    void apply(const Json& navigation);
    void reset();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
