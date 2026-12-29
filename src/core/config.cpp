#include "core/config.hpp"
#include "core/unicode.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <set>
#include <unordered_set>
#include <vector>

namespace miniexpand {

using json = nlohmann::json;

namespace {

// SAX validator that rejects duplicate object keys anywhere in a JSON document.
class DuplicateKeyChecker : public nlohmann::json_sax<json> {
public:
    std::string error;

    bool null() override { return true; }
    bool boolean(bool) override { return true; }
    bool number_integer(number_integer_t) override { return true; }
    bool number_unsigned(number_unsigned_t) override { return true; }
    bool number_float(number_float_t, const string_t &) override { return true; }
    bool string(string_t &) override { return true; }
    bool binary(binary_t &) override { return true; }

    bool start_object(std::size_t) override {
        objectKeyStack_.emplace_back();
        return true;
    }

    bool key(string_t &val) override {
        if (objectKeyStack_.empty()) {
            error = "Unexpected JSON key outside object";
            return false;
        }
        auto &seen = objectKeyStack_.back();
        if (!seen.insert(val).second) {
            error = "Duplicate JSON key: \"" + val + "\"";
            return false;
        }
        return true;
    }

    bool end_object() override {
        if (!objectKeyStack_.empty()) {
            objectKeyStack_.pop_back();
        }
        return true;
    }

    bool start_array(std::size_t) override { return true; }
    bool end_array() override { return true; }

    bool parse_error(std::size_t position, const std::string &, const json::exception &ex) override {
        error = "JSON parse error at byte " + std::to_string(position) + ": " + ex.what();
        return false;
    }

private:
    std::vector<std::unordered_set<std::string>> objectKeyStack_;
};

ParseResult<json> parseStrictJsonObject(std::string_view jsonText) {
    ParseResult<json> res;
    if (!isValidUtf8(jsonText)) {
        res.error = "Input JSON is not valid UTF-8";
        return res;
    }

    DuplicateKeyChecker checker;
    const bool saxOk = json::sax_parse(jsonText.begin(), jsonText.end(), &checker);
    if (!saxOk) {
        res.error = checker.error.empty() ? "Malformed JSON" : checker.error;
        return res;
    }

    json doc = json::parse(jsonText.begin(), jsonText.end(), nullptr, false);
    if (doc.is_discarded()) {
        res.error = "Malformed JSON";
        return res;
    }
    if (!doc.is_object()) {
        res.error = "Top-level JSON value must be an object";
        return res;
    }
    res.ok = true;
    res.value = std::move(doc);
    return res;
}

std::optional<std::string> rejectUnknownKeys(
    const json &obj,
    const std::set<std::string> &allowed,
    const std::string &context) {
    for (auto it = obj.begin(); it != obj.end(); ++it) {
        if (!allowed.contains(it.key())) {
            return "Unknown key \"" + it.key() + "\" in " + context;
        }
    }
    return std::nullopt;
}

std::optional<bool> readOptionalBool(const json &obj, const std::string &key, const std::string &ctx, std::string &err) {
    auto it = obj.find(key);
    if (it == obj.end()) {
        return std::nullopt;
    }
    if (!it->is_boolean()) {
        err = ctx + "." + key + " must be a boolean";
        return std::nullopt;
    }
    return it->get<bool>();
}

std::optional<int64_t> readOptionalInt64(const json &obj, const std::string &key, const std::string &ctx, std::string &err) {
    auto it = obj.find(key);
    if (it == obj.end()) {
        return std::nullopt;
    }
    if (!it->is_number_integer() && !it->is_number_unsigned()) {
        err = ctx + "." + key + " must be an integer";
        return std::nullopt;
    }
    if (it->is_number_unsigned()) {
        const auto u = it->get<uint64_t>();
        if (u > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
            err = ctx + "." + key + " integer overflow";
            return std::nullopt;
        }
        return static_cast<int64_t>(u);
    }
    return it->get<int64_t>();
}

std::optional<std::string> readOptionalString(const json &obj, const std::string &key, const std::string &ctx, std::string &err) {
    auto it = obj.find(key);
    if (it == obj.end()) {
        return std::nullopt;
    }
    if (!it->is_string()) {
        err = ctx + "." + key + " must be a string";
        return std::nullopt;
    }
    return it->get<std::string>();
}

} // namespace

std::optional<std::string> validateProfileId(std::string_view id) {
    if (!isValidAsciiId(id)) {
        return "Profile ID must be non-empty ASCII letters, digits, underscore, or hyphen";
    }
    return std::nullopt;
}

std::optional<std::string> validatePresetId(std::string_view id) {
    if (!isValidAsciiId(id)) {
        return "Preset ID must be non-empty ASCII letters, digits, underscore, or hyphen";
    }
    return std::nullopt;
}

std::optional<std::string> validateTrigger(std::string_view trigger) {
    if (trigger.empty()) {
        return "Trigger must not be empty";
    }
    if (!isValidUtf8(trigger)) {
        return "Trigger must be valid UTF-8";
    }
    if (hasForbiddenControlChars(trigger, false)) {
        return "Trigger must not contain control characters";
    }
    return std::nullopt;
}

std::optional<std::string> validateReplacement(std::string_view text) {
    if (!isValidUtf8(text)) {
        return "Replacement must be valid UTF-8";
    }
    if (hasForbiddenControlChars(text, true)) {
        return "Replacement contains unsupported control characters (only newline, CR, and tab are allowed)";
    }
    return std::nullopt;
}

std::optional<std::string> validateTextField(std::string_view text, std::string_view fieldName) {
    if (!isValidUtf8(text)) {
        return std::string(fieldName) + " must be valid UTF-8";
    }
    if (hasForbiddenControlChars(text, true)) {
        return std::string(fieldName) + " contains unsupported control characters";
    }
    return std::nullopt;
}

std::optional<std::string> validatePriority(int64_t priority) {
    if (priority < kMinPriority || priority > kMaxPriority) {
        return "Priority must be between " + std::to_string(kMinPriority) +
               " and " + std::to_string(kMaxPriority);
    }
    return std::nullopt;
}

std::string_view toString(ExpansionMode mode) {
    switch (mode) {
    case ExpansionMode::Explicit:
        return "explicit";
    case ExpansionMode::Automatic:
        return "automatic";
    }
    return "explicit";
}

std::string_view toString(LookupBackend backend) {
    switch (backend) {
    case LookupBackend::Rofi:
        return "rofi";
    case LookupBackend::Qt:
        return "qt";
    }
    return "rofi";
}

std::optional<std::string> triggerMatchKey(std::string_view trigger, bool caseSensitive) {
    if (!isValidUtf8(trigger)) {
        return std::nullopt;
    }
    if (caseSensitive) {
        return std::string(trigger);
    }
    return foldCaseUnicode(trigger);
}

ParseResult<BaseConfig> parseBaseConfigJson(std::string_view jsonText) {
    ParseResult<BaseConfig> result;
    auto parsed = parseStrictJsonObject(jsonText);
    if (!parsed.ok) {
        result.error = parsed.error;
        return result;
    }
    const json &root = parsed.value;

    if (auto err = rejectUnknownKeys(root, {"schemaVersion", "settings", "runtime", "lookup", "profiles", "presets"}, "config")) {
        result.error = *err;
        return result;
    }

    std::string err;
    auto schemaVer = readOptionalInt64(root, "schemaVersion", "config", err);
    if (!err.empty()) {
        result.error = err;
        return result;
    }
    if (!schemaVer.has_value()) {
        result.error = "config.schemaVersion is required";
        return result;
    }
    if (*schemaVer != kSchemaVersion) {
        result.error = "Unsupported config.schemaVersion: " + std::to_string(*schemaVer) +
                       " (expected " + std::to_string(kSchemaVersion) + ")";
        return result;
    }

    BaseConfig cfg;
    cfg.schemaVersion = static_cast<int>(*schemaVer);

    // settings
    if (auto it = root.find("settings"); it != root.end()) {
        if (!it->is_object()) {
            result.error = "config.settings must be an object";
            return result;
        }
        const json &s = *it;
        if (auto uerr = rejectUnknownKeys(s, {
                "enabled", "expansionMode", "confirmKey", "inlineSearchKey",
                "caseSensitive", "disableDuringComposition", "disableInPasswordFields"}, "config.settings")) {
            result.error = *uerr;
            return result;
        }
        if (auto v = readOptionalBool(s, "enabled", "config.settings", err)) cfg.settings.enabled = *v;
        if (!err.empty()) { result.error = err; return result; }

        if (auto v = readOptionalString(s, "expansionMode", "config.settings", err)) {
            if (*v == "explicit") cfg.settings.expansionMode = ExpansionMode::Explicit;
            else if (*v == "automatic") cfg.settings.expansionMode = ExpansionMode::Automatic;
            else {
                result.error = "config.settings.expansionMode must be \"explicit\" or \"automatic\"";
                return result;
            }
        }
        if (!err.empty()) { result.error = err; return result; }

        if (auto v = readOptionalString(s, "confirmKey", "config.settings", err)) {
            if (v->empty() || !isValidUtf8(*v) || hasForbiddenControlChars(*v, false)) {
                result.error = "config.settings.confirmKey must be a valid non-empty key specification";
                return result;
            }
            cfg.settings.confirmKey = *v;
        }
        if (!err.empty()) { result.error = err; return result; }

        if (auto v = readOptionalString(s, "inlineSearchKey", "config.settings", err)) {
            if (v->empty() || !isValidUtf8(*v) || hasForbiddenControlChars(*v, false)) {
                result.error = "config.settings.inlineSearchKey must be a valid non-empty key specification";
                return result;
            }
            cfg.settings.inlineSearchKey = *v;
        }
        if (!err.empty()) { result.error = err; return result; }

        if (auto v = readOptionalBool(s, "caseSensitive", "config.settings", err)) cfg.settings.caseSensitive = *v;
        if (!err.empty()) { result.error = err; return result; }

        if (auto v = readOptionalBool(s, "disableDuringComposition", "config.settings", err)) cfg.settings.disableDuringComposition = *v;
        if (!err.empty()) { result.error = err; return result; }

        if (auto v = readOptionalBool(s, "disableInPasswordFields", "config.settings", err)) cfg.settings.disableInPasswordFields = *v;
        if (!err.empty()) { result.error = err; return result; }
    }

    if (!cfg.settings.disableDuringComposition) {
        result.error = "config.settings.disableDuringComposition must remain true in v1";
        return result;
    }
    if (!cfg.settings.disableInPasswordFields) {
        result.error = "config.settings.disableInPasswordFields must remain true in v1";
        return result;
    }

    // runtime
    if (auto it = root.find("runtime"); it != root.end()) {
        if (!it->is_object()) {
            result.error = "config.runtime must be an object";
            return result;
        }
        const json &r = *it;
        if (auto uerr = rejectUnknownKeys(r, {
                "enable", "persistAcrossReboot", "resetOnHomeManagerSwitch",
                "warnOnUncommittedChanges", "recoverySnapshot"}, "config.runtime")) {
            result.error = *uerr;
            return result;
        }
        if (auto v = readOptionalBool(r, "enable", "config.runtime", err)) cfg.runtime.enable = *v;
        if (!err.empty()) { result.error = err; return result; }
        if (auto v = readOptionalBool(r, "persistAcrossReboot", "config.runtime", err)) cfg.runtime.persistAcrossReboot = *v;
        if (!err.empty()) { result.error = err; return result; }
        if (auto v = readOptionalBool(r, "resetOnHomeManagerSwitch", "config.runtime", err)) cfg.runtime.resetOnHomeManagerSwitch = *v;
        if (!err.empty()) { result.error = err; return result; }
        if (auto v = readOptionalBool(r, "warnOnUncommittedChanges", "config.runtime", err)) cfg.runtime.warnOnUncommittedChanges = *v;
        if (!err.empty()) { result.error = err; return result; }
        if (auto rsIt = r.find("recoverySnapshot"); rsIt != r.end()) {
            if (!rsIt->is_object()) {
                result.error = "config.runtime.recoverySnapshot must be an object";
                return result;
            }
            if (auto uerr = rejectUnknownKeys(*rsIt, {"enable", "maxSnapshots"}, "config.runtime.recoverySnapshot")) {
                result.error = *uerr;
                return result;
            }
            if (auto v = readOptionalBool(*rsIt, "enable", "config.runtime.recoverySnapshot", err)) {
                cfg.runtime.recoverySnapshot.enable = *v;
            }
            if (!err.empty()) { result.error = err; return result; }
            if (auto v = readOptionalInt64(*rsIt, "maxSnapshots", "config.runtime.recoverySnapshot", err)) {
                if (*v < 1 || *v > 100) {
                    result.error = "config.runtime.recoverySnapshot.maxSnapshots must be between 1 and 100";
                    return result;
                }
                cfg.runtime.recoverySnapshot.maxSnapshots = static_cast<int>(*v);
            }
            if (!err.empty()) { result.error = err; return result; }
        }
    }

    if (!cfg.runtime.resetOnHomeManagerSwitch) {
        result.error = "config.runtime.resetOnHomeManagerSwitch must remain true in v1";
        return result;
    }

    // lookup
    if (auto it = root.find("lookup"); it != root.end()) {
        if (!it->is_object()) {
            result.error = "config.lookup must be an object";
            return result;
        }
        const json &l = *it;
        if (auto uerr = rejectUnknownKeys(l, {
                "backend", "showDisabled", "showShadowed", "showPreview"}, "config.lookup")) {
            result.error = *uerr;
            return result;
        }
        if (auto v = readOptionalString(l, "backend", "config.lookup", err)) {
            if (*v == "rofi") cfg.lookup.backend = LookupBackend::Rofi;
            else if (*v == "qt") cfg.lookup.backend = LookupBackend::Qt;
            else {
                result.error = "config.lookup.backend must be \"rofi\" or \"qt\"";
                return result;
            }
        }
        if (!err.empty()) { result.error = err; return result; }
        if (auto v = readOptionalBool(l, "showDisabled", "config.lookup", err)) cfg.lookup.showDisabled = *v;
        if (!err.empty()) { result.error = err; return result; }
        if (auto v = readOptionalBool(l, "showShadowed", "config.lookup", err)) cfg.lookup.showShadowed = *v;
        if (!err.empty()) { result.error = err; return result; }
        if (auto v = readOptionalBool(l, "showPreview", "config.lookup", err)) cfg.lookup.showPreview = *v;
        if (!err.empty()) { result.error = err; return result; }
    }

    // profiles
    if (auto it = root.find("profiles"); it != root.end()) {
        if (!it->is_object()) {
            result.error = "config.profiles must be an object";
            return result;
        }
        for (auto pit = it->begin(); pit != it->end(); ++pit) {
            const std::string &pid = pit.key();
            if (auto perr = validateProfileId(pid)) {
                result.error = "Invalid profile ID \"" + pid + "\": " + *perr;
                return result;
            }
            if (!pit.value().is_object()) {
                result.error = "config.profiles." + pid + " must be an object";
                return result;
            }
            const json &pobj = pit.value();
            const std::string pctx = "config.profiles." + pid;
            if (auto uerr = rejectUnknownKeys(pobj, {"enable", "priority", "snippets"}, pctx)) {
                result.error = *uerr;
                return result;
            }
            ProfileConfig pcfg;
            if (auto v = readOptionalBool(pobj, "enable", pctx, err)) pcfg.enable = *v;
            if (!err.empty()) { result.error = err; return result; }
            if (auto v = readOptionalInt64(pobj, "priority", pctx, err)) {
                if (auto prerr = validatePriority(*v)) {
                    result.error = pctx + ".priority: " + *prerr;
                    return result;
                }
                pcfg.priority = *v;
            }
            if (!err.empty()) { result.error = err; return result; }

            if (auto sit = pobj.find("snippets"); sit != pobj.end()) {
                if (!sit->is_object()) {
                    result.error = pctx + ".snippets must be an object";
                    return result;
                }
                std::unordered_set<std::string> foldedKeys;
                for (auto snit = sit->begin(); snit != sit->end(); ++snit) {
                    const std::string &trigger = snit.key();
                    if (auto terr = validateTrigger(trigger)) {
                        result.error = pctx + ".snippets: invalid trigger: " + *terr;
                        return result;
                    }
                    auto matchKey = triggerMatchKey(trigger, cfg.settings.caseSensitive);
                    if (!matchKey.has_value()) {
                        result.error = pctx + ".snippets: failed to fold trigger case";
                        return result;
                    }
                    if (!foldedKeys.insert(*matchKey).second) {
                        result.error = pctx + ".snippets: case-insensitive trigger collision involving \"" + trigger + "\"";
                        return result;
                    }
                    if (!snit.value().is_object()) {
                        result.error = pctx + ".snippets.\"" + trigger + "\" must be an object";
                        return result;
                    }
                    const json &sobj = snit.value();
                    const std::string sctx = pctx + ".snippets.\"" + trigger + "\"";
                    if (auto uerr = rejectUnknownKeys(sobj, {"enable", "replace", "description", "tags"}, sctx)) {
                        result.error = *uerr;
                        return result;
                    }
                    SnippetConfig scfg;
                    if (auto v = readOptionalBool(sobj, "enable", sctx, err)) scfg.enable = *v;
                    if (!err.empty()) { result.error = err; return result; }

                    auto rep = readOptionalString(sobj, "replace", sctx, err);
                    if (!err.empty()) { result.error = err; return result; }
                    if (!rep.has_value()) {
                        result.error = sctx + ".replace is required";
                        return result;
                    }
                    if (auto rerr = validateReplacement(*rep)) {
                        result.error = sctx + ".replace: " + *rerr;
                        return result;
                    }
                    scfg.replace = std::move(*rep);

                    if (auto v = readOptionalString(sobj, "description", sctx, err)) {
                        if (auto derr = validateTextField(*v, "description")) {
                            result.error = sctx + ": " + *derr;
                            return result;
                        }
                        scfg.description = std::move(*v);
                    }
                    if (!err.empty()) { result.error = err; return result; }

                    if (auto tgit = sobj.find("tags"); tgit != sobj.end()) {
                        if (!tgit->is_array()) {
                            result.error = sctx + ".tags must be an array of strings";
                            return result;
                        }
                        for (const auto &tagVal : *tgit) {
                            if (!tagVal.is_string()) {
                                result.error = sctx + ".tags entries must be strings";
                                return result;
                            }
                            auto tagStr = tagVal.get<std::string>();
                            if (auto tgerr = validateTextField(tagStr, "tag")) {
                                result.error = sctx + ": " + *tgerr;
                                return result;
                            }
                            scfg.tags.push_back(std::move(tagStr));
                        }
                    }

                    pcfg.snippets.emplace(trigger, std::move(scfg));
                }
            }

            cfg.profiles.emplace(pid, std::move(pcfg));
        }
    }

    // presets
    if (auto it = root.find("presets"); it != root.end()) {
        if (!it->is_object()) {
            result.error = "config.presets must be an object";
            return result;
        }
        for (auto prit = it->begin(); prit != it->end(); ++prit) {
            const std::string &presetId = prit.key();
            if (auto prerr = validatePresetId(presetId)) {
                result.error = "Invalid preset ID \"" + presetId + "\": " + *prerr;
                return result;
            }
            if (!prit.value().is_object()) {
                result.error = "config.presets." + presetId + " must be an object";
                return result;
            }
            const std::string prctx = "config.presets." + presetId;
            if (auto uerr = rejectUnknownKeys(prit.value(), {"profiles"}, prctx)) {
                result.error = *uerr;
                return result;
            }
            PresetConfig preset;
            if (auto proit = prit.value().find("profiles"); proit != prit.value().end()) {
                if (!proit->is_array()) {
                    result.error = prctx + ".profiles must be an array of profile IDs";
                    return result;
                }
                for (const auto &pidVal : *proit) {
                    if (!pidVal.is_string()) {
                        result.error = prctx + ".profiles entries must be strings";
                        return result;
                    }
                    auto pid = pidVal.get<std::string>();
                    if (!cfg.profiles.contains(pid)) {
                        result.error = prctx + ".profiles references unknown profile \"" + pid + "\"";
                        return result;
                    }
                    if (std::find(preset.profiles.begin(), preset.profiles.end(), pid) == preset.profiles.end()) {
                        preset.profiles.push_back(std::move(pid));
                    }
                }
            }
            cfg.presets.emplace(presetId, std::move(preset));
        }
    }

    result.ok = true;
    result.value = std::move(cfg);
    return result;
}

ParseResult<OverridesConfig> parseOverridesJson(std::string_view jsonText) {
    ParseResult<OverridesConfig> result;
    auto parsed = parseStrictJsonObject(jsonText);
    if (!parsed.ok) {
        result.error = parsed.error;
        return result;
    }
    const json &root = parsed.value;

    if (auto err = rejectUnknownKeys(root, {"schemaVersion", "activationToken", "revision", "settings", "activePreset", "profiles"}, "overrides")) {
        result.error = *err;
        return result;
    }

    std::string err;
    auto schemaVer = readOptionalInt64(root, "schemaVersion", "overrides", err);
    if (!err.empty()) { result.error = err; return result; }
    if (!schemaVer.has_value() || *schemaVer != kSchemaVersion) {
        result.error = "Invalid or unsupported overrides.schemaVersion";
        return result;
    }

    OverridesConfig ov;
    ov.schemaVersion = static_cast<int>(*schemaVer);

    if (auto tok = readOptionalString(root, "activationToken", "overrides", err)) {
        if (tok->empty() || !isValidUtf8(*tok) || hasForbiddenControlChars(*tok, false)) {
            result.error = "overrides.activationToken must be a valid non-empty string";
            return result;
        }
        ov.activationToken = std::move(*tok);
    } else {
        result.error = err.empty() ? "overrides.activationToken is required" : err;
        return result;
    }

    if (auto rit = root.find("revision"); rit != root.end()) {
        if (rit->is_number_unsigned()) {
            ov.revision = rit->get<uint64_t>();
        } else if (rit->is_number_integer() && rit->get<int64_t>() >= 0) {
            ov.revision = static_cast<uint64_t>(rit->get<int64_t>());
        } else {
            result.error = "overrides.revision must be a non-negative integer";
            return result;
        }
    }

    if (auto sit = root.find("settings"); sit != root.end()) {
        if (!sit->is_object()) {
            result.error = "overrides.settings must be an object";
            return result;
        }
        if (auto uerr = rejectUnknownKeys(*sit, {"enabled"}, "overrides.settings")) {
            result.error = *uerr;
            return result;
        }
        ov.settings.enabled = readOptionalBool(*sit, "enabled", "overrides.settings", err);
        if (!err.empty()) { result.error = err; return result; }
    }

    if (auto v = readOptionalString(root, "activePreset", "overrides", err)) {
        if (auto perr = validatePresetId(*v)) {
            result.error = "overrides.activePreset: " + *perr;
            return result;
        }
        ov.activePreset = std::move(*v);
    }
    if (!err.empty()) { result.error = err; return result; }

    if (auto pit = root.find("profiles"); pit != root.end()) {
        if (!pit->is_object()) {
            result.error = "overrides.profiles must be an object";
            return result;
        }
        for (auto it = pit->begin(); it != pit->end(); ++it) {
            const std::string &pid = it.key();
            if (auto perr = validateProfileId(pid)) {
                result.error = "overrides.profiles: invalid profile ID \"" + pid + "\": " + *perr;
                return result;
            }
            if (!it.value().is_object()) {
                result.error = "overrides.profiles." + pid + " must be an object";
                return result;
            }
            const std::string pctx = "overrides.profiles." + pid;
            const json &pobj = it.value();
            if (auto uerr = rejectUnknownKeys(pobj, {"enable", "priority", "snippets"}, pctx)) {
                result.error = *uerr;
                return result;
            }
            ProfileOverride pov;
            pov.enable = readOptionalBool(pobj, "enable", pctx, err);
            if (!err.empty()) { result.error = err; return result; }
            pov.priority = readOptionalInt64(pobj, "priority", pctx, err);
            if (!err.empty()) { result.error = err; return result; }
            if (pov.priority.has_value()) {
                if (auto prerr = validatePriority(*pov.priority)) {
                    result.error = pctx + ".priority: " + *prerr;
                    return result;
                }
            }
            if (auto snit = pobj.find("snippets"); snit != pobj.end()) {
                if (!snit->is_object()) {
                    result.error = pctx + ".snippets must be an object";
                    return result;
                }
                for (auto sit2 = snit->begin(); sit2 != snit->end(); ++sit2) {
                    const std::string &trigger = sit2.key();
                    if (auto terr = validateTrigger(trigger)) {
                        result.error = pctx + ".snippets: invalid trigger: " + *terr;
                        return result;
                    }
                    if (!sit2.value().is_object()) {
                        result.error = pctx + ".snippets.\"" + trigger + "\" must be an object";
                        return result;
                    }
                    const std::string sctx = pctx + ".snippets.\"" + trigger + "\"";
                    const json &sobj = sit2.value();
                    if (auto uerr = rejectUnknownKeys(sobj, {"enable", "replace", "description", "tags"}, sctx)) {
                        result.error = *uerr;
                        return result;
                    }
                    SnippetOverride sov;
                    sov.enable = readOptionalBool(sobj, "enable", sctx, err);
                    if (!err.empty()) { result.error = err; return result; }
                    sov.replace = readOptionalString(sobj, "replace", sctx, err);
                    if (!err.empty()) { result.error = err; return result; }
                    if (sov.replace.has_value()) {
                        if (auto rerr = validateReplacement(*sov.replace)) {
                            result.error = sctx + ".replace: " + *rerr;
                            return result;
                        }
                    }
                    sov.description = readOptionalString(sobj, "description", sctx, err);
                    if (!err.empty()) { result.error = err; return result; }
                    if (sov.description.has_value()) {
                        if (auto derr = validateTextField(*sov.description, "description")) {
                            result.error = sctx + ": " + *derr;
                            return result;
                        }
                    }
                    if (auto tgit = sobj.find("tags"); tgit != sobj.end()) {
                        if (!tgit->is_array()) {
                            result.error = sctx + ".tags must be an array of strings";
                            return result;
                        }
                        std::vector<std::string> tags;
                        for (const auto &tagVal : *tgit) {
                            if (!tagVal.is_string()) {
                                result.error = sctx + ".tags entries must be strings";
                                return result;
                            }
                            auto tagStr = tagVal.get<std::string>();
                            if (auto tgerr = validateTextField(tagStr, "tag")) {
                                result.error = sctx + ": " + *tgerr;
                                return result;
                            }
                            tags.push_back(std::move(tagStr));
                        }
                        sov.tags = std::move(tags);
                    }
                    pov.snippets.emplace(trigger, std::move(sov));
                }
            }
            ov.profiles.emplace(pid, std::move(pov));
        }
    }

    result.ok = true;
    result.value = std::move(ov);
    return result;
}

std::optional<std::string> validateOverridesAgainstBase(
    const BaseConfig &base,
    const OverridesConfig &overrides,
    const std::optional<std::string> &expectedToken) {
    if (expectedToken.has_value() && overrides.activationToken != *expectedToken) {
        return "Activation token mismatch (stale runtime state ignored; falling back to base config)";
    }

    if (overrides.activePreset.has_value() && !base.presets.contains(*overrides.activePreset)) {
        return "Overrides reference unknown preset \"" + *overrides.activePreset + "\"";
    }

    for (const auto &[pid, pov] : overrides.profiles) {
        auto baseProfIt = base.profiles.find(pid);
        if (baseProfIt == base.profiles.end()) {
            return "Overrides reference unknown profile \"" + pid + "\"";
        }
        const auto &baseProf = baseProfIt->second;

        // Track effective triggers for case-insensitive collision detection
        std::unordered_map<std::string, std::string> seenKeys;
        if (!base.settings.caseSensitive) {
            for (const auto &[bTrig, _] : baseProf.snippets) {
                if (auto mk = triggerMatchKey(bTrig, false)) {
                    seenKeys.emplace(*mk, bTrig);
                }
            }
        }

        for (const auto &[trigger, sov] : pov.snippets) {
            const bool existsInBase = baseProf.snippets.contains(trigger);
            if (!sov.isUpsert()) {
                if (!existsInBase) {
                    return "Overrides reference nonexistent snippet \"" + trigger +
                           "\" in profile \"" + pid + "\" without replacement text";
                }
                if (sov.description.has_value() || sov.tags.has_value()) {
                    return "Override metadata without replacement text is not allowed for \"" +
                           trigger + "\" in profile \"" + pid + "\"";
                }
            } else if (!base.settings.caseSensitive && !existsInBase) {
                if (auto mk = triggerMatchKey(trigger, false)) {
                    auto it = seenKeys.find(*mk);
                    if (it != seenKeys.end() && it->second != trigger) {
                        return "Case-insensitive collision in profile \"" + pid + "\" between \"" +
                               it->second + "\" and \"" + trigger + "\"";
                    }
                    seenKeys.emplace(*mk, trigger);
                }
            }
        }
    }

    return std::nullopt;
}

void pruneRedundantOverrides(const BaseConfig &base, OverridesConfig &overrides) {
    if (overrides.settings.enabled.has_value() && *overrides.settings.enabled == base.settings.enabled) {
        overrides.settings.enabled.reset();
    }

    for (auto pit = overrides.profiles.begin(); pit != overrides.profiles.end();) {
        auto bit = base.profiles.find(pit->first);
        if (bit == base.profiles.end()) {
            ++pit;
            continue;
        }
        const auto &bprof = bit->second;
        auto &pov = pit->second;

        if (pov.enable.has_value() && *pov.enable == bprof.enable) {
            pov.enable.reset();
        }
        if (pov.priority.has_value() && *pov.priority == bprof.priority) {
            pov.priority.reset();
        }

        for (auto sit = pov.snippets.begin(); sit != pov.snippets.end();) {
            auto bsit = bprof.snippets.find(sit->first);
            auto &sov = sit->second;
            if (bsit != bprof.snippets.end()) {
                const auto &bsnip = bsit->second;
                if (!sov.isUpsert()) {
                    if (sov.enable.has_value() && *sov.enable == bsnip.enable) {
                        sov.enable.reset();
                    }
                } else {
                    const bool sameReplace = (*sov.replace == bsnip.replace);
                    const bool sameEnable = (!sov.enable.has_value() || *sov.enable == bsnip.enable);
                    const bool sameDesc = (!sov.description.has_value() || *sov.description == bsnip.description);
                    const bool sameTags = (!sov.tags.has_value() || *sov.tags == bsnip.tags);
                    if (sameReplace && sameEnable && sameDesc && sameTags) {
                        sit = pov.snippets.erase(sit);
                        continue;
                    }
                }
            }
            if (sov.isEmpty()) {
                sit = pov.snippets.erase(sit);
            } else {
                ++sit;
            }
        }

        if (pov.isEmpty()) {
            pit = overrides.profiles.erase(pit);
        } else {
            ++pit;
        }
    }
}

std::string serializeOverridesJson(const OverridesConfig &overrides) {
    json root = json::object();
    root["schemaVersion"] = overrides.schemaVersion;
    root["activationToken"] = overrides.activationToken;
    root["revision"] = overrides.revision;

    if (overrides.settings.enabled.has_value()) {
        root["settings"] = json{{"enabled", *overrides.settings.enabled}};
    }
    if (overrides.activePreset.has_value()) {
        root["activePreset"] = *overrides.activePreset;
    }

    if (!overrides.profiles.empty()) {
        json profs = json::object();
        for (const auto &[pid, pov] : overrides.profiles) {
            if (pov.isEmpty()) continue;
            json pobj = json::object();
            if (pov.enable.has_value()) pobj["enable"] = *pov.enable;
            if (pov.priority.has_value()) pobj["priority"] = *pov.priority;
            if (!pov.snippets.empty()) {
                json snips = json::object();
                for (const auto &[trigger, sov] : pov.snippets) {
                    if (sov.isEmpty()) continue;
                    json sobj = json::object();
                    if (sov.replace.has_value()) sobj["replace"] = *sov.replace;
                    if (sov.enable.has_value()) sobj["enable"] = *sov.enable;
                    if (sov.description.has_value()) sobj["description"] = *sov.description;
                    if (sov.tags.has_value()) sobj["tags"] = *sov.tags;
                    snips[trigger] = std::move(sobj);
                }
                if (!snips.empty()) pobj["snippets"] = std::move(snips);
            }
            if (!pobj.empty()) profs[pid] = std::move(pobj);
        }
        if (!profs.empty()) root["profiles"] = std::move(profs);
    }

    return root.dump(2) + "\n";
}

} // namespace miniexpand
