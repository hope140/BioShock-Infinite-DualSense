#pragma once

#include "common/config.h"
#include <cstdint>
#include <optional>
#include <string>

namespace bsi_gui {

enum class ConfigSaveResult { Saved, Conflict, Unreadable, Busy, Failed };

// No path or device identity is included in messages that may be copied into a report.
const char* ConfigSaveMessage(ConfigSaveResult result);

// One instance per destination. Loaded settings and the on-disk version must be
// captured together. A template used as a fallback is never the game save target.
class ConfigGuard {
public:
    bool Load(const std::wstring& target, const std::wstring& fallback,
              bsi_ds::ModConfig& out, bool isTemplate = false);
    // confirm applies only to the exact version returned by the preceding Conflict.
    ConfigSaveResult Save(const bsi_ds::ModConfig& cfg, bool confirm = false);

    bool HasPrevious() const { return previous_.has_value(); }
    bool Previous(bsi_ds::ModConfig& out) const;

private:
    struct Revision {
        bool exists = false;
        uint32_t volume = 0;
        uint64_t fileId = 0;
        uint64_t written = 0;
        std::string content;
        bool operator==(const Revision&) const = default;
    };
    static bool Inspect(const std::wstring& path, Revision& revision, bsi_ds::ModConfig& values);

    std::wstring target_;
    bool template_ = false;
    Revision baseline_;
    std::optional<Revision> conflict_;
    bsi_ds::ModConfig loaded_{};
    std::optional<bsi_ds::ModConfig> previous_;
};

} // namespace bsi_gui
