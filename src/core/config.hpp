#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace miniexpand {

constexpr int kSchemaVersion = 1;
constexpr int64_t kMinPriority = -1000000;
constexpr int64_t kMaxPriority = 1000000;

enum class ExpansionMode {
    Explicit,
    Automatic,
};

enum class LookupBackend {
    Rofi,
    Qt,
};

struct SettingsConfig {
    bool enabled = true;
    ExpansionMode expansionMode = ExpansionMode::Explicit;
    std::string confirmKey = "Tab";
    std::string inlineSearchKey = "Control+semicolon";
    bool caseSensitive = true;
    bool disableDuringComposition = true;
    bool disableInPasswordFields = true;
};

struct RecoverySnapshotConfig {
    bool enable = false;
    int maxSnapshots = 5;
};

struct RuntimeConfig {
    bool enable = true;
    bool persistAcrossReboot = true;
    bool resetOnHomeManagerSwitch = true;
    bool warnOnUncommittedChanges = true;
    RecoverySnapshotConfig recoverySnapshot;
};

struct LookupConfig {
    LookupBackend backend = LookupBackend::Rofi;
    bool showDisabled = false;
    bool showShadowed = true;
    bool showPreview = true;
};

struct SnippetConfig {
    bool enable = true;
    std::string replace;
    std::string description;
    std::vector<std::string> tags;
};

struct ProfileConfig {
    bool enable = true;
    int64_t priority = 0;
    std::map<std::string, SnippetConfig> snippets;
};

struct PresetConfig {
    std::vector<std::string> profiles;
};

struct BaseConfig {
    int schemaVersion = kSchemaVersion;
    SettingsConfig settings;
    RuntimeConfig runtime;
    LookupConfig lookup;
    std::map<std::string, ProfileConfig> profiles;
    std::map<std::string, PresetConfig> presets;
};

struct SettingsOverride {
    std::optional<bool> enabled;
};

struct SnippetOverride {
    std::optional<bool> enable;
    std::optional<std::string> replace; // Presence marks temporary upsert
    std::optional<std::string> description;
    std::optional<std::vector<std::string>> tags;

    bool isUpsert() const { return replace.has_value(); }
    bool isEmpty() const {
        return !enable.has_value() && !replace.has_value() &&
               !description.has_value() && !tags.has_value();
    }
};

struct ProfileOverride {
    std::optional<bool> enable;
    std::optional<int64_t> priority;
    std::map<std::string, SnippetOverride> snippets;

    bool isEmpty() const {
        return !enable.has_value() && !priority.has_value() && snippets.empty();
    }
};

struct OverridesConfig {
    int schemaVersion = kSchemaVersion;
    std::string activationToken;
    uint64_t revision = 0;
    SettingsOverride settings;
    std::optional<std::string> activePreset;
    std::map<std::string, ProfileOverride> profiles;
};

template <typename T>
struct ParseResult {
    bool ok = false;
    T value{};
    std::string error;
};

// Validation helpers
std::optional<std::string> validateProfileId(std::string_view id);
std::optional<std::string> validatePresetId(std::string_view id);
std::optional<std::string> validateTrigger(std::string_view trigger);
std::optional<std::string> validateReplacement(std::string_view text);
std::optional<std::string> validateTextField(std::string_view text, std::string_view fieldName);
std::optional<std::string> validatePriority(int64_t priority);

// JSON parsing with duplicate-key rejection and strict schema validation
ParseResult<BaseConfig> parseBaseConfigJson(std::string_view jsonText);
ParseResult<OverridesConfig> parseOverridesJson(std::string_view jsonText);

// Cross-validates overrides against base config and expected activation token (if present)
std::optional<std::string> validateOverridesAgainstBase(
    const BaseConfig &base,
    const OverridesConfig &overrides,
    const std::optional<std::string> &expectedToken);

// Removes override entries that match base identically (keeping clean diffs/exports)
void pruneRedundantOverrides(const BaseConfig &base, OverridesConfig &overrides);

// Serialization
std::string serializeOverridesJson(const OverridesConfig &overrides);

// Enum string helpers
std::string_view toString(ExpansionMode mode);
std::string_view toString(LookupBackend backend);

// Returns trigger match key (exact or ICU Unicode case-folded)
std::optional<std::string> triggerMatchKey(std::string_view trigger, bool caseSensitive);

} // namespace miniexpand
