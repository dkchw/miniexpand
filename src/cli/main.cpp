#include "core/config.hpp"
#include "core/matcher.hpp"
#include "core/nix_export.hpp"
#include "core/paths.hpp"
#include "core/process.hpp"
#include "core/resolve.hpp"
#include "core/state.hpp"
#include "core/unicode.hpp"

#include <nlohmann/json.hpp>
#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using json = nlohmann::json;
using namespace miniexpand;

constexpr int kExitOk = 0;
constexpr int kExitRuntime = 1;
constexpr int kExitUsage = 2;
constexpr int kExitNotFound = 3;

std::string sanitizeSingleLine(std::string_view text, size_t maxChars = 72) {
    std::string out;
    out.reserve(std::min(text.size(), maxChars + 8));
    for (size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else out.push_back(c);
        if (out.size() >= maxChars) {
            out += "...";
            break;
        }
    }
    return out;
}

std::string readAllStdin() {
    std::ostringstream os;
    os << std::cin.rdbuf();
    return os.str();
}

void printHelp() {
    std::cout
        << "MiniExpand " << MINIEXPAND_VERSION << " — Native Wayland text expander\n\n"
        << "Usage: miniexpand <command> [options]\n\n"
        << "Commands:\n"
        << "  status [--json]                     Show current state, revision, pending changes, and diagnostics\n"
        << "  pause                               Pause text expansion globally (preserves lookup)\n"
        << "  resume                              Resume text expansion globally\n"
        << "  profile list [--json]               List profiles with priority and status\n"
        << "  profile enable <ID>                 Temporarily enable a profile\n"
        << "  profile disable <ID>                Temporarily disable a profile\n"
        << "  profile priority <ID> <INT>         Temporarily set profile priority (-1000000..1000000)\n"
        << "  preset list [--json]                List configured presets\n"
        << "  preset apply <ID>                   Atomically apply preset's enabled profile set\n"
        << "  snippet list [--all] [--json]       List active (or all) snippets\n"
        << "  snippet add <PROFILE> <TRIGGER> [--text TEXT | --stdin] [--description DESC] [--replace] [--allow-empty]\n"
        << "                                      Add or update a temporary snippet\n"
        << "  snippet enable <PROFILE> <TRIGGER>  Temporarily enable a snippet\n"
        << "  snippet disable <PROFILE> <TRIGGER> Temporarily disable a snippet\n"
        << "  snippet remove <PROFILE> <TRIGGER>  Remove a temporary snippet addition/override\n"
        << "  get <TRIGGER>                       Print effective replacement text to stdout\n"
        << "  copy <TRIGGER>                      Copy effective replacement text to clipboard via wl-copy\n"
        << "  search <QUERY> [--all] [--json]     Search snippets (Unicode case-insensitive)\n"
        << "  lookup [--backend rofi|qt] [--stdout]\n"
        << "                                      Interactive snippet lookup (copies selection to clipboard)\n"
        << "  tray                                Run the Qt6 system tray process\n"
        << "  manage [--tab profiles|snippets|add] Open the management window (launches tray if absent)\n"
        << "  diff [--json]                       Show pending temporary overrides vs base Nix config\n"
        << "  export [--format nix] [--profile ID --trigger TRIGGER] [--module | --relative] [--output PATH]\n"
        << "                                      Export changed configuration as valid Nix code\n"
        << "  reset [--yes] [--keep-recovery [MAX]]\n"
        << "                                      Discard all temporary overrides (optional private backup)\n"
        << "  validate [--config PATH]            Validate base JSON configuration\n"
        << "  doctor [--json]                     Run environment and integration diagnostics\n"
        << "  internal activation-reset [--config PATH] [--state-dir DIR] [--runtime-dir DIR] [--notify] [--keep-recovery [MAX]]\n"
        << "                                      Home Manager activation reset hook\n";
}

void printDiagnostics(const ResolvedSnapshot &snap) {
    for (const auto &d : snap.diagnostics) {
        std::cerr << "warning: " << d << "\n";
    }
    for (const auto &w : snap.warnings) {
        std::cerr << "warning: " << w << "\n";
    }
}

std::string findSiblingBinary(const char *argv0, const std::string &name) {
    std::error_code ec;
    auto selfPath = std::filesystem::read_symlink("/proc/self/exe", ec);
    if (!ec) {
        auto candidate = selfPath.parent_path() / name;
        if (std::filesystem::exists(candidate, ec) && ::access(candidate.c_str(), X_OK) == 0) {
            return candidate.string();
        }
    }
    if (argv0) {
        auto p = std::filesystem::path(argv0).parent_path() / name;
        if (!p.empty() && std::filesystem::exists(p, ec) && ::access(p.c_str(), X_OK) == 0) {
            return p.string();
        }
    }
    if (executableExists(name)) {
        return name;
    }
    return {};
}

bool parseStrictInt64(std::string_view s, int64_t &out) {
    if (s.empty()) return false;
    try {
        size_t pos = 0;
        std::string str(s);
        long long val = std::stoll(str, &pos, 10);
        if (pos != str.size()) return false;
        out = static_cast<int64_t>(val);
        return true;
    } catch (...) {
        return false;
    }
}

int handleMutationResult(const MutationResult &res, std::string_view successMsg = "") {
    if (!res.ok) {
        std::cerr << "error: " << res.error << "\n";
        if (res.notFound) return kExitNotFound;
        if (res.usageError) return kExitUsage;
        return kExitRuntime;
    }
    if (res.snapshot) {
        printDiagnostics(*res.snapshot);
    }
    if (!successMsg.empty()) {
        std::cout << successMsg << "\n";
    }
    return kExitOk;
}

int cmdStatus(const std::vector<std::string> &args) {
    bool asJson = false;
    for (const auto &a : args) {
        if (a == "--json") asJson = true;
        else { std::cerr << "error: unknown option: " << a << "\n"; return kExitUsage; }
    }
    auto snap = loadSnapshot();
    const Paths paths = resolvePaths();
    size_t activeSnippets = snap->activeByMatchKey.size();
    size_t enabledProfiles = 0;
    for (const auto &[_, p] : snap->profiles) {
        if (p.effectiveEnable) ++enabledProfiles;
    }

    if (asJson) {
        json out = {
            {"version", MINIEXPAND_VERSION},
            {"baseLoaded", snap->baseLoaded},
            {"overridesValid", snap->overridesValid},
            {"enabled", snap->effectiveEnabled},
            {"paused", !snap->effectiveEnabled},
            {"expansionMode", toString(snap->base.settings.expansionMode)},
            {"automaticModeSupported", true},
            {"automaticModePolicy", "dual-verified"},
            {"confirmKey", snap->base.settings.confirmKey},
            {"inlineSearchKey", snap->base.settings.inlineSearchKey},
            {"caseSensitive", snap->base.settings.caseSensitive},
            {"runtimeEnabled", snap->base.runtime.enable},
            {"persistAcrossReboot", snap->base.runtime.persistAcrossReboot},
            {"revision", snap->revision},
            {"pendingChanges", snap->pendingChangeCount},
            {"activePreset", snap->activePreset.has_value() ? json(*snap->activePreset) : json(nullptr)},
            {"profilesTotal", snap->profiles.size()},
            {"profilesEnabled", enabledProfiles},
            {"snippetsTotal", snap->snippets.size()},
            {"snippetsActive", activeSnippets},
            {"configFile", paths.configFile.string()},
            {"diagnostics", snap->diagnostics},
            {"warnings", snap->warnings},
        };
        std::cout << out.dump(2) << "\n";
        return snap->baseLoaded ? kExitOk : kExitUsage;
    }

    std::cout << "MiniExpand " << MINIEXPAND_VERSION << "\n";
    std::cout << "State: " << (snap->effectiveEnabled ? "active" : "expansion paused (lookup available)")
              << " (" << toString(snap->base.settings.expansionMode) << " mode"
              << (snap->base.settings.expansionMode == ExpansionMode::Automatic ? " - dual-verified" : "")
              << ")\n";
    std::cout << "Base config: " << (snap->baseLoaded ? "valid" : "INVALID")
              << " (" << paths.configFile.string() << ")\n";
    std::cout << "Overrides: " << (snap->overridesValid ? "valid" : "INVALID (failed closed to base)") << "\n";
    std::cout << "Revision: " << snap->revision << "\n";
    std::cout << "Pending changes: " << snap->pendingChangeCount << "\n";
    if (snap->activePreset.has_value()) {
        std::cout << "Active preset: " << *snap->activePreset << "\n";
    }
    std::cout << "Profiles: " << enabledProfiles << "/" << snap->profiles.size() << " enabled\n";
    std::cout << "Snippets: " << activeSnippets << " active (" << snap->snippets.size() << " total)\n";
    printDiagnostics(*snap);
    return snap->baseLoaded ? kExitOk : kExitUsage;
}

int cmdSetEnabled(bool enabled) {
    auto res = mutateOverrides({}, [enabled](const BaseConfig &, OverridesConfig &ov) {
        MutationResult mr;
        ov.settings.enabled = enabled;
        mr.ok = true;
        return mr;
    });
    return handleMutationResult(res, enabled ? "Expansion resumed." : "Expansion paused (manual lookup remains available).");
}

int cmdProfile(const std::vector<std::string> &args) {
    if (args.empty()) {
        std::cerr << "error: missing profile subcommand (list|enable|disable|priority)\n";
        return kExitUsage;
    }
    const auto &sub = args[0];

    if (sub == "list") {
        bool asJson = false;
        for (size_t i = 1; i < args.size(); ++i) {
            if (args[i] == "--json") asJson = true;
            else { std::cerr << "error: unknown option: " << args[i] << "\n"; return kExitUsage; }
        }
        auto snap = loadSnapshot();
        if (!snap->baseLoaded) {
            printDiagnostics(*snap);
            return kExitUsage;
        }
        std::vector<const EffectiveProfile *> ordered;
        for (const auto &[_, p] : snap->profiles) ordered.push_back(&p);
        std::sort(ordered.begin(), ordered.end(), [](const EffectiveProfile *a, const EffectiveProfile *b) {
            if (a->effectivePriority != b->effectivePriority) return a->effectivePriority > b->effectivePriority;
            return a->id < b->id;
        });

        if (asJson) {
            json arr = json::array();
            for (const auto *p : ordered) {
                arr.push_back({
                    {"id", p->id},
                    {"enable", p->effectiveEnable},
                    {"baseEnable", p->baseEnable},
                    {"priority", p->effectivePriority},
                    {"basePriority", p->basePriority},
                    {"enableOverridden", p->isEnableOverridden},
                    {"priorityOverridden", p->isPriorityOverridden},
                    {"snippetCount", p->snippetCount},
                    {"activeSnippetCount", p->activeSnippetCount},
                });
            }
            std::cout << arr.dump(2) << "\n";
            return kExitOk;
        }

        printDiagnostics(*snap);
        for (const auto *p : ordered) {
            std::cout << (p->effectiveEnable ? "[on ] " : "[off] ")
                      << p->id
                      << "  priority=" << p->effectivePriority
                      << "  snippets=" << p->activeSnippetCount << "/" << p->snippetCount;
            if (p->isEnableOverridden || p->isPriorityOverridden) {
                std::cout << "  (temporary)";
            }
            std::cout << "\n";
        }
        return kExitOk;
    }

    if (sub == "enable" || sub == "disable") {
        if (args.size() != 2) {
            std::cerr << "error: usage: miniexpand profile " << sub << " <ID>\n";
            return kExitUsage;
        }
        const bool enable = (sub == "enable");
        const std::string &id = args[1];
        auto res = mutateOverrides({}, [&](const BaseConfig &base, OverridesConfig &ov) {
            MutationResult mr;
            if (!base.profiles.contains(id)) {
                mr.notFound = true;
                mr.error = "Unknown profile: " + id;
                return mr;
            }
            ov.profiles[id].enable = enable;
            ov.activePreset.reset();
            mr.ok = true;
            return mr;
        });
        return handleMutationResult(res, "Profile \"" + id + "\" " + (enable ? "enabled" : "disabled") + " (temporary).");
    }

    if (sub == "priority") {
        if (args.size() != 3) {
            std::cerr << "error: usage: miniexpand profile priority <ID> <INT>\n";
            return kExitUsage;
        }
        const std::string &id = args[1];
        int64_t priority = 0;
        if (!parseStrictInt64(args[2], priority)) {
            std::cerr << "error: priority must be an integer\n";
            return kExitUsage;
        }
        if (auto perr = validatePriority(priority)) {
            std::cerr << "error: " << *perr << "\n";
            return kExitUsage;
        }
        auto res = mutateOverrides({}, [&](const BaseConfig &base, OverridesConfig &ov) {
            MutationResult mr;
            if (!base.profiles.contains(id)) {
                mr.notFound = true;
                mr.error = "Unknown profile: " + id;
                return mr;
            }
            ov.profiles[id].priority = priority;
            mr.ok = true;
            return mr;
        });
        return handleMutationResult(res, "Profile \"" + id + "\" priority set to " + std::to_string(priority) + " (temporary).");
    }

    std::cerr << "error: unknown profile subcommand: " << sub << "\n";
    return kExitUsage;
}

int cmdPreset(const std::vector<std::string> &args) {
    if (args.empty()) {
        std::cerr << "error: missing preset subcommand (list|apply)\n";
        return kExitUsage;
    }
    if (args[0] == "list") {
        bool asJson = false;
        for (size_t i = 1; i < args.size(); ++i) {
            if (args[i] == "--json") asJson = true;
            else { std::cerr << "error: unknown option: " << args[i] << "\n"; return kExitUsage; }
        }
        auto snap = loadSnapshot();
        if (!snap->baseLoaded) { printDiagnostics(*snap); return kExitUsage; }
        if (asJson) {
            json arr = json::array();
            for (const auto &[id, p] : snap->base.presets) {
                arr.push_back({
                    {"id", id},
                    {"profiles", p.profiles},
                    {"active", snap->activePreset.has_value() && *snap->activePreset == id},
                });
            }
            std::cout << arr.dump(2) << "\n";
            return kExitOk;
        }
        for (const auto &[id, p] : snap->base.presets) {
            std::cout << ((snap->activePreset == id) ? "* " : "  ") << id << ":";
            for (const auto &pid : p.profiles) std::cout << " " << pid;
            std::cout << "\n";
        }
        return kExitOk;
    }
    if (args[0] == "apply") {
        if (args.size() != 2) {
            std::cerr << "error: usage: miniexpand preset apply <ID>\n";
            return kExitUsage;
        }
        const std::string &presetId = args[1];
        auto res = mutateOverrides({}, [&](const BaseConfig &base, OverridesConfig &ov) {
            MutationResult mr;
            auto it = base.presets.find(presetId);
            if (it == base.presets.end()) {
                mr.notFound = true;
                mr.error = "Unknown preset: " + presetId;
                return mr;
            }
            const auto &enabledList = it->second.profiles;
            // Atomically set enabled profile set while preserving priorities and snippet overrides
            for (const auto &[pid, _] : base.profiles) {
                const bool shouldEnable = std::find(enabledList.begin(), enabledList.end(), pid) != enabledList.end();
                ov.profiles[pid].enable = shouldEnable;
            }
            ov.activePreset = presetId;
            mr.ok = true;
            return mr;
        });
        return handleMutationResult(res, "Applied preset \"" + presetId + "\" (temporary).");
    }
    std::cerr << "error: unknown preset subcommand: " << args[0] << "\n";
    return kExitUsage;
}

json snippetToJson(const EffectiveSnippet &s) {
    return {
        {"profile", s.profileId},
        {"trigger", s.trigger},
        {"replace", s.replace},
        {"description", s.description},
        {"tags", s.tags},
        {"status", toString(s.status)},
        {"enable", s.effectiveEnable},
        {"baseExists", s.baseExists},
        {"temporary", s.isTemporary},
        {"enableOverridden", s.isEnableOverridden},
        {"profileEnabled", s.profileEnabled},
        {"profilePriority", s.profilePriority},
        {"winnerProfile", s.winnerProfileId},
        {"tieConflict", s.isTieConflict},
        {"reason", s.shadowedReason},
    };
}

int cmdSnippet(const std::vector<std::string> &args) {
    if (args.empty()) {
        std::cerr << "error: missing snippet subcommand (list|add|enable|disable|remove)\n";
        return kExitUsage;
    }
    const auto &sub = args[0];

    if (sub == "list") {
        bool showAll = false;
        bool asJson = false;
        for (size_t i = 1; i < args.size(); ++i) {
            if (args[i] == "--all") showAll = true;
            else if (args[i] == "--json") asJson = true;
            else { std::cerr << "error: unknown option: " << args[i] << "\n"; return kExitUsage; }
        }
        auto snap = loadSnapshot();
        if (!snap->baseLoaded) { printDiagnostics(*snap); return kExitUsage; }

        if (asJson) {
            json arr = json::array();
            for (const auto &s : snap->snippets) {
                if (!showAll && s.status != SnippetStatus::Active) continue;
                arr.push_back(snippetToJson(s));
            }
            std::cout << arr.dump(2) << "\n";
            return kExitOk;
        }
        printDiagnostics(*snap);
        for (const auto &s : snap->snippets) {
            if (!showAll && s.status != SnippetStatus::Active) continue;
            std::cout << s.trigger << "\t[" << s.profileId << "]\t"
                      << toString(s.status)
                      << (s.isTemporary ? ",temp" : "")
                      << "\t" << sanitizeSingleLine(s.replace);
            if (!s.shadowedReason.empty() && s.status != SnippetStatus::Active) {
                std::cout << "\t(" << s.shadowedReason << ")";
            }
            std::cout << "\n";
        }
        return kExitOk;
    }

    if (sub == "add") {
        if (args.size() < 3) {
            std::cerr << "error: usage: miniexpand snippet add <PROFILE> <TRIGGER> [--text TEXT | --stdin] [--description DESC] [--replace] [--allow-empty]\n";
            return kExitUsage;
        }
        const std::string &profileId = args[1];
        const std::string &trigger = args[2];
        bool hasText = false;
        bool useStdin = false;
        bool allowReplace = false;
        bool allowEmpty = false;
        std::string text;
        std::optional<std::string> description;

        for (size_t i = 3; i < args.size(); ++i) {
            if (args[i] == "--text") {
                if (i + 1 >= args.size()) { std::cerr << "error: --text requires a value\n"; return kExitUsage; }
                if (useStdin) { std::cerr << "error: --text and --stdin are mutually exclusive\n"; return kExitUsage; }
                text = args[++i];
                hasText = true;
            } else if (args[i] == "--stdin") {
                if (hasText) { std::cerr << "error: --text and --stdin are mutually exclusive\n"; return kExitUsage; }
                useStdin = true;
            } else if (args[i] == "--description") {
                if (i + 1 >= args.size()) { std::cerr << "error: --description requires a value\n"; return kExitUsage; }
                description = args[++i];
            } else if (args[i] == "--replace") {
                allowReplace = true;
            } else if (args[i] == "--allow-empty") {
                allowEmpty = true;
            } else {
                std::cerr << "error: unknown option: " << args[i] << "\n";
                return kExitUsage;
            }
        }
        if (useStdin) {
            text = readAllStdin();
            hasText = true;
        }
        if (!hasText) {
            std::cerr << "error: provide either --text TEXT or --stdin\n";
            return kExitUsage;
        }
        if (auto terr = validateTrigger(trigger)) {
            std::cerr << "error: " << *terr << "\n";
            return kExitUsage;
        }
        if (auto rerr = validateReplacement(text)) {
            std::cerr << "error: " << *rerr << "\n";
            return kExitUsage;
        }
        if (text.empty() && !allowEmpty) {
            std::cerr << "error: empty replacement requires --allow-empty confirmation\n";
            return kExitUsage;
        }
        if (description.has_value()) {
            if (auto derr = validateTextField(*description, "description")) {
                std::cerr << "error: " << *derr << "\n";
                return kExitUsage;
            }
        }

        auto res = mutateOverrides({}, [&](const BaseConfig &base, OverridesConfig &ov) {
            MutationResult mr;
            auto bpit = base.profiles.find(profileId);
            if (bpit == base.profiles.end()) {
                mr.notFound = true;
                mr.error = "Unknown profile: " + profileId;
                return mr;
            }
            const bool existsInBase = bpit->second.snippets.contains(trigger);
            bool existsInOv = false;
            if (auto opit = ov.profiles.find(profileId); opit != ov.profiles.end()) {
                auto osit = opit->second.snippets.find(trigger);
                if (osit != opit->second.snippets.end() && osit->second.isUpsert()) {
                    existsInOv = true;
                }
            }
            if ((existsInBase || existsInOv) && !allowReplace) {
                mr.usageError = true;
                mr.error = "Snippet \"" + trigger + "\" already exists in profile \"" + profileId +
                           "\" (pass --replace to overwrite temporarily)";
                return mr;
            }
            auto &sov = ov.profiles[profileId].snippets[trigger];
            sov.replace = text;
            sov.enable = true;
            if (description.has_value()) {
                sov.description = *description;
            }
            mr.ok = true;
            return mr;
        });
        return handleMutationResult(
            res,
            "Saved temporary snippet \"" + trigger + "\" in profile \"" + profileId +
                "\". (Survives reboot; removed on next Home Manager activation unless copied to Nix.)");
    }

    if (sub == "enable" || sub == "disable") {
        if (args.size() != 3) {
            std::cerr << "error: usage: miniexpand snippet " << sub << " <PROFILE> <TRIGGER>\n";
            return kExitUsage;
        }
        const std::string &profileId = args[1];
        const std::string &trigger = args[2];
        const bool enable = (sub == "enable");
        auto res = mutateOverrides({}, [&](const BaseConfig &base, OverridesConfig &ov) {
            MutationResult mr;
            auto bpit = base.profiles.find(profileId);
            if (bpit == base.profiles.end()) {
                mr.notFound = true;
                mr.error = "Unknown profile: " + profileId;
                return mr;
            }
            const bool existsInBase = bpit->second.snippets.contains(trigger);
            bool isTempUpsert = false;
            if (auto opit = ov.profiles.find(profileId); opit != ov.profiles.end()) {
                if (auto osit = opit->second.snippets.find(trigger); osit != opit->second.snippets.end()) {
                    isTempUpsert = osit->second.isUpsert();
                }
            }
            if (!existsInBase && !isTempUpsert) {
                mr.notFound = true;
                mr.error = "Snippet \"" + trigger + "\" not found in profile \"" + profileId + "\"";
                return mr;
            }
            ov.profiles[profileId].snippets[trigger].enable = enable;
            mr.ok = true;
            return mr;
        });
        return handleMutationResult(res, "Snippet \"" + trigger + "\" in \"" + profileId + "\" " + (enable ? "enabled" : "disabled") + " (temporary).");
    }

    if (sub == "remove") {
        if (args.size() != 3) {
            std::cerr << "error: usage: miniexpand snippet remove <PROFILE> <TRIGGER>\n";
            return kExitUsage;
        }
        const std::string &profileId = args[1];
        const std::string &trigger = args[2];
        auto res = mutateOverrides({}, [&](const BaseConfig &base, OverridesConfig &ov) {
            MutationResult mr;
            if (!base.profiles.contains(profileId)) {
                mr.notFound = true;
                mr.error = "Unknown profile: " + profileId;
                return mr;
            }
            auto opit = ov.profiles.find(profileId);
            if (opit == ov.profiles.end() || !opit->second.snippets.contains(trigger)) {
                if (base.profiles.at(profileId).snippets.contains(trigger)) {
                    mr.usageError = true;
                    mr.error = "Cannot remove permanent snippet \"" + trigger + "\"; use `miniexpand snippet disable` instead";
                } else {
                    mr.notFound = true;
                    mr.error = "Temporary snippet/override \"" + trigger + "\" not found in profile \"" + profileId + "\"";
                }
                return mr;
            }
            opit->second.snippets.erase(trigger);
            mr.ok = true;
            return mr;
        });
        return handleMutationResult(res, "Removed temporary snippet/override \"" + trigger + "\" in \"" + profileId + "\".");
    }

    std::cerr << "error: unknown snippet subcommand: " << sub << "\n";
    return kExitUsage;
}

int cmdGet(const std::vector<std::string> &args) {
    if (args.size() != 1) {
        std::cerr << "error: usage: miniexpand get <TRIGGER>\n";
        return kExitUsage;
    }
    auto snap = loadSnapshot();
    if (!snap->baseLoaded) { printDiagnostics(*snap); return kExitUsage; }
    const auto *snip = snap->findActiveByTrigger(args[0]);
    if (!snip) {
        std::cerr << "error: active trigger not found: " << args[0] << "\n";
        return kExitNotFound;
    }
    std::cout << snip->replace;
    return kExitOk;
}

int cmdCopy(const std::vector<std::string> &args) {
    if (args.size() != 1) {
        std::cerr << "error: usage: miniexpand copy <TRIGGER>\n";
        return kExitUsage;
    }
    auto snap = loadSnapshot();
    if (!snap->baseLoaded) { printDiagnostics(*snap); return kExitUsage; }
    const auto *snip = snap->findActiveByTrigger(args[0]);
    if (!snip) {
        std::cerr << "error: active trigger not found: " << args[0] << "\n";
        return kExitNotFound;
    }
    std::string err;
    if (!copyViaWlCopy(snip->replace, &err)) {
        std::cerr << "error: clipboard copy failed: " << err << "\n";
        return kExitRuntime;
    }
    return kExitOk;
}

int cmdSearch(const std::vector<std::string> &args) {
    if (args.empty()) {
        std::cerr << "error: usage: miniexpand search <QUERY> [--all] [--json]\n";
        return kExitUsage;
    }
    const std::string &query = args[0];
    bool showAll = false;
    bool asJson = false;
    for (size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "--all") showAll = true;
        else if (args[i] == "--json") asJson = true;
        else { std::cerr << "error: unknown option: " << args[i] << "\n"; return kExitUsage; }
    }
    auto snap = loadSnapshot();
    if (!snap->baseLoaded) { printDiagnostics(*snap); return kExitUsage; }
    Matcher matcher(snap);
    auto hits = matcher.search(query, showAll, showAll || snap->base.lookup.showShadowed);

    if (asJson) {
        json arr = json::array();
        for (const auto &h : hits) arr.push_back(snippetToJson(snap->snippets[h.snippetIndex]));
        std::cout << arr.dump(2) << "\n";
        return kExitOk;
    }
    for (const auto &h : hits) {
        const auto &s = snap->snippets[h.snippetIndex];
        std::cout << s.trigger << "\t[" << s.profileId << "]\t" << toString(s.status)
                  << "\t" << sanitizeSingleLine(s.replace) << "\n";
    }
    return kExitOk;
}

int cmdLookup(const char *argv0, const std::vector<std::string> &args) {
    std::optional<LookupBackend> backendOverride;
    bool toStdout = false;
    for (size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "--backend") {
            if (i + 1 >= args.size()) { std::cerr << "error: --backend requires rofi or qt\n"; return kExitUsage; }
            const auto &b = args[++i];
            if (b == "rofi") backendOverride = LookupBackend::Rofi;
            else if (b == "qt") backendOverride = LookupBackend::Qt;
            else { std::cerr << "error: invalid backend: " << b << "\n"; return kExitUsage; }
        } else if (args[i] == "--stdout") {
            toStdout = true;
        } else {
            std::cerr << "error: unknown option: " << args[i] << "\n";
            return kExitUsage;
        }
    }

    auto snap = loadSnapshot();
    if (!snap->baseLoaded) { printDiagnostics(*snap); return kExitUsage; }
    LookupBackend backend = backendOverride.value_or(snap->base.lookup.backend);

    if (backend == LookupBackend::Qt) {
        std::string trayBin = findSiblingBinary(argv0, "miniexpand-tray");
        if (trayBin.empty()) {
            std::cerr << "error: miniexpand-tray not found for Qt lookup backend\n";
            return kExitRuntime;
        }
        std::vector<std::string> argv = {trayBin, "--lookup"};
        if (toStdout) argv.push_back("--stdout");
        auto res = runProcess(argv, "", true, false, 0);
        if (!res.started) {
            std::cerr << "error: " << res.error << "\n";
            return kExitRuntime;
        }
        if (toStdout && res.exitCode == 0) {
            std::cout << res.stdoutData;
        }
        if (res.exitCode != 0 && !res.stderrData.empty()) {
            std::cerr << res.stderrData;
        }
        return res.exitCode == 0 ? kExitOk : (res.exitCode == 1 ? kExitOk : kExitRuntime);
    }

    // Rofi backend (selects stable index via -format i, zero shell interpolation)
    Matcher matcher(snap);
    auto hits = matcher.search("", snap->base.lookup.showDisabled, snap->base.lookup.showShadowed);
    if (hits.empty()) {
        std::cerr << "info: no matching snippets available\n";
        return kExitNotFound;
    }

    std::vector<std::string> rows;
    rows.reserve(hits.size());
    for (const auto &h : hits) {
        const auto &s = snap->snippets[h.snippetIndex];
        std::string row = s.trigger + "  [" + s.profileId;
        if (s.status != SnippetStatus::Active) {
            row += ":" + std::string(toString(s.status));
        }
        if (s.isTemporary) {
            row += ",temp";
        }
        row += "]";
        if (snap->base.lookup.showPreview) {
            row += "  ->  " + sanitizeSingleLine(s.replace, 80);
        }
        rows.push_back(std::move(row));
    }

    bool failed = false;
    std::string err;
    auto selected = runRofiDmenu(rows, snap->effectiveEnabled ? "MiniExpand" : "MiniExpand (paused)", &failed, &err);
    if (failed) {
        std::cerr << "error: rofi lookup failed: " << err << "\n";
        return kExitRuntime;
    }
    if (!selected.has_value()) {
        return kExitOk; // user cancelled
    }

    const auto &chosen = snap->snippets[hits[*selected].snippetIndex];
    if (toStdout) {
        std::cout << chosen.replace;
        return kExitOk;
    }
    if (!copyViaWlCopy(chosen.replace, &err)) {
        std::cerr << "error: clipboard copy failed: " << err << "\n";
        return kExitRuntime;
    }
    return kExitOk;
}

int cmdTray(const char *argv0) {
    std::string trayBin = findSiblingBinary(argv0, "miniexpand-tray");
    if (trayBin.empty()) {
        std::cerr << "error: miniexpand-tray binary not found\n";
        return kExitRuntime;
    }
    ::execl(trayBin.c_str(), trayBin.c_str(), static_cast<char *>(nullptr));
    std::cerr << "error: failed to exec miniexpand-tray\n";
    return kExitRuntime;
}

int cmdManage(const char *argv0, const std::vector<std::string> &args) {
    std::string tab;
    for (size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "--tab" && i + 1 < args.size()) {
            tab = args[++i];
            if (tab != "profiles" && tab != "snippets" && tab != "add") {
                std::cerr << "error: invalid tab (expected profiles, snippets, or add)\n";
                return kExitUsage;
            }
        } else {
            std::cerr << "error: unknown option: " << args[i] << "\n";
            return kExitUsage;
        }
    }
    std::string trayBin = findSiblingBinary(argv0, "miniexpand-tray");
    if (trayBin.empty()) {
        std::cerr << "error: miniexpand-tray binary not found\n";
        return kExitRuntime;
    }
    std::vector<std::string> argv = {trayBin, "--show"};
    if (!tab.empty()) {
        argv.push_back("--tab");
        argv.push_back(tab);
    }
    std::string err;
    if (!spawnDetached(argv, &err)) {
        std::cerr << "error: failed to launch miniexpand-tray: " << err << "\n";
        return kExitRuntime;
    }
    return kExitOk;
}

int cmdDiff(const std::vector<std::string> &args) {
    bool asJson = false;
    for (const auto &a : args) {
        if (a == "--json") asJson = true;
        else { std::cerr << "error: unknown option: " << a << "\n"; return kExitUsage; }
    }
    auto snap = loadSnapshot();
    if (!snap->baseLoaded) { printDiagnostics(*snap); return kExitUsage; }
    auto diffs = computeDiff(*snap);

    if (asJson) {
        json arr = json::array();
        for (const auto &d : diffs) {
            json obj = {{"kind", d.kind}, {"summary", d.summary}};
            if (!d.profileId.empty()) obj["profile"] = d.profileId;
            if (!d.trigger.empty()) obj["trigger"] = d.trigger;
            if (d.hasOldBool) obj["oldBool"] = d.oldBool;
            if (d.hasNewBool) obj["newBool"] = d.newBool;
            if (d.hasOldInt) obj["oldInt"] = d.oldInt;
            if (d.hasNewInt) obj["newInt"] = d.newInt;
            if (d.hasOldText) obj["oldText"] = d.oldText;
            if (d.hasNewText) obj["newText"] = d.newText;
            arr.push_back(std::move(obj));
        }
        std::cout << json{
            {"revision", snap->revision},
            {"pendingChanges", diffs.size()},
            {"overridesValid", snap->overridesValid},
            {"changes", arr},
        }.dump(2) << "\n";
        return kExitOk;
    }

    printDiagnostics(*snap);
    if (diffs.empty()) {
        std::cout << "No pending temporary changes.\n";
        return kExitOk;
    }
    std::cout << diffs.size() << " pending temporary change(s) (revision " << snap->revision << "):\n";
    for (const auto &d : diffs) {
        std::cout << "  - " << d.summary << "\n";
    }
    return kExitOk;
}

int cmdExport(const std::vector<std::string> &args) {
    std::string format = "nix";
    std::optional<std::string> profileId;
    std::optional<std::string> trigger;
    std::optional<std::string> outputPath;
    ExportScope scope = ExportScope::ModuleAttr;
    bool scopeExplicit = false;

    for (size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "--format" && i + 1 < args.size()) {
            format = args[++i];
        } else if (args[i] == "--profile" && i + 1 < args.size()) {
            profileId = args[++i];
        } else if (args[i] == "--trigger" && i + 1 < args.size()) {
            trigger = args[++i];
        } else if (args[i] == "--output" && i + 1 < args.size()) {
            outputPath = args[++i];
        } else if (args[i] == "--module") {
            if (scopeExplicit) { std::cerr << "error: --module and --relative are mutually exclusive\n"; return kExitUsage; }
            scope = ExportScope::Module;
            scopeExplicit = true;
        } else if (args[i] == "--relative") {
            if (scopeExplicit) { std::cerr << "error: --module and --relative are mutually exclusive\n"; return kExitUsage; }
            scope = ExportScope::Relative;
            scopeExplicit = true;
        } else {
            std::cerr << "error: unknown option: " << args[i] << "\n";
            return kExitUsage;
        }
    }

    if (format != "nix") {
        std::cerr << "error: unsupported export format: " << format << " (only \"nix\" is supported)\n";
        return kExitUsage;
    }
    if (profileId.has_value() != trigger.has_value()) {
        std::cerr << "error: --profile and --trigger must be provided together\n";
        return kExitUsage;
    }

    auto snap = loadSnapshot();
    if (!snap->baseLoaded) { printDiagnostics(*snap); return kExitUsage; }

    ExportResult res;
    if (profileId.has_value() && trigger.has_value()) {
        if (!snap->findByIdentity(*profileId, *trigger)) {
            std::cerr << "error: snippet not found: profile \"" << *profileId << "\", trigger \"" << *trigger << "\"\n";
            return kExitNotFound;
        }
        res = exportSnippetNix(*snap, *profileId, *trigger, scope);
    } else {
        res = exportAllChangesNix(*snap, scope);
    }

    if (!res.ok) {
        std::cerr << "error: export failed: " << res.error << "\n";
        return kExitUsage;
    }

    if (outputPath.has_value()) {
        std::string writeErr;
        std::filesystem::path target(*outputPath);
        if (target.is_relative()) {
            target = std::filesystem::current_path() / target;
        }
        if (!atomicWriteFile(target, res.nix, 0644, &writeErr)) {
            std::cerr << "error: failed to write " << target.string() << ": " << writeErr << "\n";
            return kExitRuntime;
        }
        std::cerr << "Exported Nix to " << target.string() << "\n";
        return kExitOk;
    }

    std::cout << res.nix;
    return kExitOk;
}

int cmdReset(const std::vector<std::string> &args) {
    bool yes = false;
    ResetOptions opts;
    opts.resetBothStateDirs = false;
    for (size_t i = 0; i < args.size(); ++i) {
        const auto &a = args[i];
        if (a == "--yes" || a == "-y") yes = true;
        else if (a == "--keep-recovery") {
            opts.enableRecoverySnapshot = true;
            if (i + 1 < args.size() && args[i + 1].rfind("--", 0) != 0) {
                int64_t val = 0;
                if (!parseStrictInt64(args[++i], val) || val < 1 || val > 100) {
                    std::cerr << "error: --keep-recovery MAX must be an integer between 1 and 100\n";
                    return kExitUsage;
                }
                opts.maxRecoverySnapshots = static_cast<int>(val);
            }
        } else { std::cerr << "error: unknown option: " << a << "\n"; return kExitUsage; }
    }
    auto snap = loadSnapshot();
    if (!yes) {
        if (!::isatty(STDIN_FILENO)) {
            std::cerr << "error: non-interactive reset requires --yes\n";
            return kExitUsage;
        }
        std::cerr << "Discard " << snap->pendingChangeCount
                  << " pending temporary change(s)? Type 'yes' to confirm: ";
        std::string reply;
        if (!std::getline(std::cin, reply) || reply != "yes") {
            std::cerr << "Aborted.\n";
            return kExitOk;
        }
    }
    auto r = resetOverridesAtomic({}, opts);
    if (!r.ok) {
        std::cerr << "error: reset failed: " << r.error << "\n";
        return kExitRuntime;
    }
    std::cout << "Reset complete. Discarded " << r.discardedChanges
              << " temporary change(s) (revision " << r.newRevision << ").\n";
    for (const auto &rf : r.recoveryFiles) {
        std::cerr << "Saved private recovery snapshot: " << rf.string() << "\n";
    }
    return kExitOk;
}

int cmdValidate(const std::vector<std::string> &args) {
    std::optional<std::filesystem::path> configPath;
    for (size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "--config" && i + 1 < args.size()) {
            configPath = args[++i];
        } else {
            std::cerr << "error: unknown option: " << args[i] << "\n";
            return kExitUsage;
        }
    }
    const auto path = configPath.value_or(resolvePaths().configFile);
    auto res = loadAndValidateBaseConfig(path);
    if (!res.ok) {
        std::cerr << "error: " << res.error << "\n";
        return kExitUsage;
    }
    std::cout << "Valid MiniExpand config: " << path.string()
              << " (" << res.value.profiles.size() << " profile(s), "
              << res.value.presets.size() << " preset(s))\n";
    return kExitOk;
}

bool addonConfPresentInProfiles() {
    const std::vector<std::string> candidates = {
        "/run/current-system/sw/share/fcitx5/addon/miniexpand.conf",
        "/etc/profiles/per-user",
    };
    std::error_code ec;
    if (std::filesystem::exists(candidates[0], ec)) {
        return true;
    }
    const char *env = std::getenv("FCITX_ADDON_DIRS");
    if (env && std::string_view(env).find("miniexpand") != std::string_view::npos) {
        return true;
    }
    const char *xdgData = std::getenv("XDG_DATA_DIRS");
    if (xdgData) {
        std::string_view view(xdgData);
        size_t start = 0;
        while (start <= view.size()) {
            size_t colon = view.find(':', start);
            std::string_view dir = (colon == std::string_view::npos)
                                       ? view.substr(start)
                                       : view.substr(start, colon - start);
            if (!dir.empty()) {
                auto p = std::filesystem::path(dir) / "fcitx5" / "addon" / "miniexpand.conf";
                if (std::filesystem::exists(p, ec)) return true;
            }
            if (colon == std::string_view::npos) break;
            start = colon + 1;
        }
    }
    return false;
}

int cmdDoctor(const char *argv0, const std::vector<std::string> &args) {
    bool asJson = false;
    for (const auto &a : args) {
        if (a == "--json") asJson = true;
        else { std::cerr << "error: unknown option: " << a << "\n"; return kExitUsage; }
    }
    const Paths paths = resolvePaths();
    auto snap = loadSnapshot();
    std::string activeDirErr;
    auto activeDir = selectActiveStateDir(paths, snap->base.runtime.persistAcrossReboot, &activeDirErr);
    std::vector<std::string> permIssues;
    if (activeDir.has_value()) {
        permIssues = inspectStatePermissions(*activeDir);
    }

    const bool hasWlCopy = executableExists("wl-copy");
    const bool hasRofi = executableExists("rofi");
    const bool hasNotifySend = executableExists("notify-send");
    const bool hasTrayBin = !findSiblingBinary(argv0, "miniexpand-tray").empty();
    const bool hasWayland = (std::getenv("WAYLAND_DISPLAY") != nullptr && std::getenv("WAYLAND_DISPLAY")[0] != '\0');
    const bool hasDbus = (std::getenv("DBUS_SESSION_BUS_ADDRESS") != nullptr && std::getenv("DBUS_SESSION_BUS_ADDRESS")[0] != '\0');
    const bool hasAddonConf = addonConfPresentInProfiles();

    const char *sessionType = std::getenv("XDG_SESSION_TYPE");
    const char *desktop = std::getenv("XDG_CURRENT_DESKTOP");
    if (!desktop) desktop = std::getenv("XDG_SESSION_DESKTOP");

    bool fcitxRunning = false;
    if (executableExists("fcitx5-remote")) {
        auto r = runProcess({"fcitx5-remote"}, "", true, true, 1500);
        fcitxRunning = (r.started && r.exitCode == 0);
    }

    if (asJson) {
        json out = {
            {"version", MINIEXPAND_VERSION},
            {"baseConfigValid", snap->baseLoaded},
            {"overridesValid", snap->overridesValid},
            {"configFile", paths.configFile.string()},
            {"stateDir", activeDir.has_value() ? json(activeDir->string()) : json(nullptr)},
            {"permissionIssues", permIssues},
            {"addonDiscovered", hasAddonConf},
            {"fcitx5Running", fcitxRunning},
            {"trayBinaryAvailable", hasTrayBin},
            {"wlCopyAvailable", hasWlCopy},
            {"rofiAvailable", hasRofi},
            {"notifySendAvailable", hasNotifySend},
            {"waylandSession", hasWayland},
            {"dbusSession", hasDbus},
            {"sessionType", sessionType ? sessionType : ""},
            {"desktop", desktop ? desktop : ""},
            {"diagnostics", snap->diagnostics},
            {"warnings", snap->warnings},
        };
        std::cout << out.dump(2) << "\n";
        return kExitOk;
    }

    auto line = [](const char *label, bool ok, const std::string &detail) {
        std::cout << (ok ? "[OK]   " : "[WARN] ") << label << ": " << detail << "\n";
    };
    line("Base config", snap->baseLoaded, paths.configFile.string());
    line("Overrides", snap->overridesValid, snap->overridesValid ? ("revision " + std::to_string(snap->revision) + ", " + std::to_string(snap->pendingChangeCount) + " pending") : "failed closed to base");
    line("State permissions", permIssues.empty(), permIssues.empty() ? "OK (0700/0600)" : permIssues.front());
    line("Fcitx5 addon metadata", hasAddonConf, hasAddonConf ? "found in system/data dirs" : "not found (add package to i18n.inputMethod.fcitx5.addons)");
    line("Fcitx5 running", fcitxRunning, fcitxRunning ? "reachable via fcitx5-remote" : "not detected or fcitx5-remote unavailable");
    line("Tray binary", hasTrayBin, hasTrayBin ? "miniexpand-tray available" : "not found");
    line("wl-copy", hasWlCopy, hasWlCopy ? "available" : "not found (clipboard fallback unavailable)");
    line("rofi", hasRofi, hasRofi ? "available" : "not found (use Qt lookup backend)");
    line("notify-send", hasNotifySend, hasNotifySend ? "available" : "not found (activation notices printed to stderr)");
    line("Expansion mode", true,
         snap->base.settings.expansionMode == ExpansionMode::Explicit
             ? "explicit (confirmKey=" + snap->base.settings.confirmKey + ")"
             : "automatic (dual-verified: key/IM commit + exact surrounding text; no Tab needed)");
    line("Wayland session", hasWayland, hasWayland ? std::string(std::getenv("WAYLAND_DISPLAY")) : "WAYLAND_DISPLAY unset");
    line("D-Bus session", hasDbus, hasDbus ? "DBUS_SESSION_BUS_ADDRESS set" : "unset");
    std::cout << "Desktop: " << (desktop ? desktop : "unknown")
              << " (" << (sessionType ? sessionType : "unknown") << ")\n";
    printDiagnostics(*snap);
    return kExitOk;
}

int cmdInternal(const std::vector<std::string> &args) {
    if (args.empty() || args[0] != "activation-reset") {
        std::cerr << "error: usage: miniexpand internal activation-reset [--config PATH] [--state-dir DIR] [--runtime-dir DIR] [--notify] [--keep-recovery [MAX]]\n";
        return kExitUsage;
    }
    PathOverrides ov;
    ResetOptions opts;
    opts.resetBothStateDirs = true;
    bool notify = false;
    for (size_t i = 1; i < args.size(); ++i) {
        if (args[i] == "--config" && i + 1 < args.size()) {
            ov.configFile = args[++i];
        } else if (args[i] == "--state-dir" && i + 1 < args.size()) {
            ov.stateDir = args[++i];
        } else if (args[i] == "--runtime-dir" && i + 1 < args.size()) {
            ov.runtimeDir = args[++i];
        } else if (args[i] == "--notify") {
            notify = true;
        } else if (args[i] == "--keep-recovery") {
            opts.enableRecoverySnapshot = true;
            if (i + 1 < args.size() && args[i + 1].rfind("--", 0) != 0) {
                int64_t val = 0;
                if (!parseStrictInt64(args[++i], val) || val < 1 || val > 100) {
                    std::cerr << "error: --keep-recovery MAX must be an integer between 1 and 100\n";
                    return kExitUsage;
                }
                opts.maxRecoverySnapshots = static_cast<int>(val);
            }
        } else {
            std::cerr << "error: unknown option: " << args[i] << "\n";
            return kExitUsage;
        }
    }

    auto res = resetOverridesAtomic(ov, opts);
    if (!res.ok) {
        std::cerr << "error: activation-reset failed: " << res.error << "\n";
        return kExitRuntime;
    }
    if (res.discardedChanges > 0) {
        std::string msg = "Home Manager activation discarded " +
                          std::to_string(res.discardedChanges) +
                          " temporary MiniExpand change(s).";
        if (!res.recoveryFiles.empty()) {
            msg += " Private recovery snapshot saved in " + res.recoveryFiles.front().parent_path().string() + ".";
        }
        std::cerr << "miniexpand: " << msg << "\n";
        if (notify) {
            (void)sendDesktopNotificationCli("MiniExpand temporary changes reset", msg);
        }
    }
    return kExitOk;
}

} // namespace

int main(int argc, char *argv[]) {
    if (argc < 2) {
        printHelp();
        return kExitUsage;
    }

    std::string cmd = argv[1];
    std::vector<std::string> args;
    args.reserve(static_cast<size_t>(argc - 2));
    for (int i = 2; i < argc; ++i) {
        args.emplace_back(argv[i]);
    }

    if (cmd == "--help" || cmd == "-h" || cmd == "help") {
        printHelp();
        return kExitOk;
    }
    if (cmd == "--version" || cmd == "-v") {
        std::cout << "miniexpand " << MINIEXPAND_VERSION << "\n";
        return kExitOk;
    }
    if (cmd == "status") return cmdStatus(args);
    if (cmd == "pause") return cmdSetEnabled(false);
    if (cmd == "resume") return cmdSetEnabled(true);
    if (cmd == "profile") return cmdProfile(args);
    if (cmd == "preset") return cmdPreset(args);
    if (cmd == "snippet") return cmdSnippet(args);
    if (cmd == "get") return cmdGet(args);
    if (cmd == "copy") return cmdCopy(args);
    if (cmd == "search") return cmdSearch(args);
    if (cmd == "lookup") return cmdLookup(argv[0], args);
    if (cmd == "tray") return cmdTray(argv[0]);
    if (cmd == "manage") return cmdManage(argv[0], args);
    if (cmd == "diff") return cmdDiff(args);
    if (cmd == "export") return cmdExport(args);
    if (cmd == "reset") return cmdReset(args);
    if (cmd == "validate") return cmdValidate(args);
    if (cmd == "doctor") return cmdDoctor(argv[0], args);
    if (cmd == "internal") return cmdInternal(args);

    std::cerr << "error: unknown command: " << cmd << "\n";
    printHelp();
    return kExitUsage;
}
