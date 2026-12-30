#pragma once

#include "engine/assets/ready.hpp"
#include "engine/modules/resolver.hpp"

#include <map>
#include <string_view>

namespace maha::assets {

// A receipt for a successful full decode. Never retain geometry or texture bytes here.
// The writer and the cooked asset format stay independent of editor reuse.
class VerifiedReference {
    struct Receipt {
        std::string record_digest;
        std::string key;
        std::string content;
    };

    static auto& receipts()
    {
        thread_local std::map<std::string, Receipt> entries;
        return entries;
    }

public:
    static std::optional<ReadyAsset> load(const std::filesystem::path& project, kernel::Uuid id)
    {
        auto ready = read_ready_asset(project, id);
        if (ready) {
            const auto& record = ready->record;
            auto& cache = receipts();
            const auto uuid = id.str();
            if (cache.size() >= 128 && !cache.contains(uuid)) cache.erase(cache.begin());
            cache[uuid] = {modules::sha256(record.dump()), record.at("key").get<std::string>(),
                record.at("asset_sha256").get<std::string>() + ":" + record.at("pixels_sha256").get<std::string>()};
        }
        return ready;
    }

    // Compare the live record and both artifacts, including their parent paths. A reimport
    // under the same UUID and an in-place edit with preserved timestamps must not hit.
    static bool matches(const std::filesystem::path& project, kernel::Uuid id, std::string_view content = {})
    {
        const auto uuid = id.str();
        const auto it = receipts().find(uuid);
        if (it == receipts().end()) return false;
        const auto& previous = it->second;
        if (!content.empty() && content != previous.content) return false;
        const auto base = project / ".maha";
        const auto folder = base / "assets";
        const auto records = folder / "records";
        const auto record = records / (uuid + ".json");
        if (!ordinary_path(base, true) || !ordinary_path(folder, true) ||
            !ordinary_path(records, true) || !ordinary_path(record, false)) return false;
        const auto data = modules::Json::parse(read_file(record, max_ready_bytes), nullptr, false);
        if (data.is_discarded() || modules::sha256(data.dump()) != previous.record_digest) return false;
        const auto objects = folder / "objects";
        const auto object = objects / previous.key;
        const auto metadata = object / "asset.json";
        const auto pixels = object / "textures.rgba";
        if (!ordinary_path(objects, true) || !ordinary_path(object, true) ||
            !ordinary_path(metadata, false) || !ordinary_path(pixels, false)) return false;
        const auto digest = modules::sha256(read_file(metadata, max_metadata_bytes));
        return digest + ":" + modules::sha256(read_file(pixels, max_pixels_bytes)) == previous.content;
    }

    static bool ready(const std::filesystem::path& project, kernel::Uuid id)
    {
        return matches(project, id) || load(project, id).has_value();
    }
};

}
