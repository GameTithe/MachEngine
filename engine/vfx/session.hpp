#pragma once

#include "engine/assets/vfx_catalog.hpp"
#include "engine/contracts/render_snapshot.hpp"

namespace maha::vfx {

// A session belongs to one play world. Only advance() changes simulation time.
class Session {
public:
    explicit Session(const assets::VfxCatalog& catalog);
    ~Session();

    void reset();
    bool handles(std::string_view event) const;
    void trigger(std::string_view event, kernel::Vec3 origin, double yaw = 0);
    void advance();
    void append(contracts::RenderSnapshot& snapshot);
    modules::Json evidence() const;

private:
    struct State;
    std::unique_ptr<State> state_;
};

}
