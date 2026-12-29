#include "core/nix_export.hpp"
#include "core/config.hpp"
#include "core/unicode.hpp"

#include <sstream>

namespace miniexpand {

namespace {

std::string scopePrefix(ExportScope scope) {
    switch (scope) {
    case ExportScope::Relative:
        return "";
    case ExportScope::ModuleAttr:
    case ExportScope::Module:
        return "programs.miniexpand.";
    }
    return "programs.miniexpand.";
}

std::string indentPrefix(ExportScope scope) {
    return (scope == ExportScope::Module) ? "  " : "";
}

} // namespace

ExportResult escapeNixString(std::string_view text) {
    ExportResult res;
    if (!isValidUtf8(text)) {
        res.error = "Cannot export invalid UTF-8 string to Nix";
        return res;
    }
    if (hasForbiddenControlChars(text, true)) {
        res.error = "Cannot export string containing unsupported control characters to Nix";
        return res;
    }

    std::string out;
    out.reserve(text.size() + 8);
    out.push_back('"');

    for (size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        switch (c) {
        case '\\':
            out += "\\\\";
            break;
        case '"':
            out += "\\\"";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        case '$':
            if (i + 1 < text.size() && text[i + 1] == '{') {
                out += "\\${";
                ++i;
            } else {
                out.push_back('$');
            }
            break;
        default:
            out.push_back(c);
            break;
        }
    }

    out.push_back('"');
    res.ok = true;
    res.nix = std::move(out);
    return res;
}

ExportResult exportSnippetDefNix(
    std::string_view profileId,
    std::string_view trigger,
    bool enable,
    std::string_view replace,
    std::string_view description,
    const std::vector<std::string> &tags,
    ExportScope scope) {
    ExportResult res;
    if (auto err = validateProfileId(profileId)) { res.error = *err; return res; }
    if (auto err = validateTrigger(trigger)) { res.error = *err; return res; }
    if (auto err = validateReplacement(replace)) { res.error = *err; return res; }

    auto pEsc = escapeNixString(profileId);
    auto tEsc = escapeNixString(trigger);
    auto rEsc = escapeNixString(replace);
    if (!pEsc.ok) return pEsc;
    if (!tEsc.ok) return tEsc;
    if (!rEsc.ok) return rEsc;

    const std::string ind = indentPrefix(scope);
    const std::string pref = scopePrefix(scope);

    std::ostringstream os;
    os << ind << pref << "profiles." << pEsc.nix << ".snippets." << tEsc.nix << " = {\n";
    os << ind << "  enable = " << (enable ? "true" : "false") << ";\n";
    os << ind << "  replace = " << rEsc.nix << ";\n";
    if (!description.empty()) {
        auto dEsc = escapeNixString(description);
        if (!dEsc.ok) return dEsc;
        os << ind << "  description = " << dEsc.nix << ";\n";
    }
    if (!tags.empty()) {
        os << ind << "  tags = [";
        for (const auto &tag : tags) {
            auto tgEsc = escapeNixString(tag);
            if (!tgEsc.ok) return tgEsc;
            os << " " << tgEsc.nix;
        }
        os << " ];\n";
    }
    os << ind << "};\n";

    if (scope == ExportScope::Module) {
        res.nix = "{ ... }: {\n" + os.str() + "}\n";
    } else {
        res.nix = os.str();
    }
    res.ok = true;
    return res;
}

ExportResult exportProfileEnableNix(
    std::string_view profileId,
    bool enable,
    ExportScope scope) {
    ExportResult res;
    if (auto err = validateProfileId(profileId)) { res.error = *err; return res; }
    auto pEsc = escapeNixString(profileId);
    if (!pEsc.ok) return pEsc;
    const std::string ind = indentPrefix(scope);
    const std::string pref = scopePrefix(scope);
    std::string stmt = ind + pref + "profiles." + pEsc.nix + ".enable = " + (enable ? "true" : "false") + ";\n";
    res.nix = (scope == ExportScope::Module) ? ("{ ... }: {\n" + stmt + "}\n") : stmt;
    res.ok = true;
    return res;
}

ExportResult exportProfilePriorityNix(
    std::string_view profileId,
    int64_t priority,
    ExportScope scope) {
    ExportResult res;
    if (auto err = validateProfileId(profileId)) { res.error = *err; return res; }
    if (auto err = validatePriority(priority)) { res.error = *err; return res; }
    auto pEsc = escapeNixString(profileId);
    if (!pEsc.ok) return pEsc;
    const std::string ind = indentPrefix(scope);
    const std::string pref = scopePrefix(scope);
    std::string stmt = ind + pref + "profiles." + pEsc.nix + ".priority = " + std::to_string(priority) + ";\n";
    res.nix = (scope == ExportScope::Module) ? ("{ ... }: {\n" + stmt + "}\n") : stmt;
    res.ok = true;
    return res;
}

ExportResult exportSnippetNix(
    const ResolvedSnapshot &snapshot,
    std::string_view profileId,
    std::string_view trigger,
    ExportScope scope) {
    ExportResult res;
    const auto *snip = snapshot.findByIdentity(profileId, trigger);
    if (!snip) {
        res.error = "Snippet not found: profile \"" + std::string(profileId) +
                    "\", trigger \"" + std::string(trigger) + "\"";
        return res;
    }

    // If it's an enable-only override on a permanent snippet, export just the changed enable leaf
    if (!snip->isTemporary && snip->isEnableOverridden) {
        auto pEsc = escapeNixString(profileId);
        auto tEsc = escapeNixString(trigger);
        if (!pEsc.ok) return pEsc;
        if (!tEsc.ok) return tEsc;
        const std::string ind = indentPrefix(scope);
        const std::string pref = scopePrefix(scope);
        std::string stmt = ind + pref + "profiles." + pEsc.nix + ".snippets." + tEsc.nix +
                           ".enable = " + (snip->effectiveEnable ? "true" : "false") + ";\n";
        res.nix = (scope == ExportScope::Module) ? ("{ ... }: {\n" + stmt + "}\n") : stmt;
        res.ok = true;
        return res;
    }

    return exportSnippetDefNix(
        snip->profileId,
        snip->trigger,
        snip->effectiveEnable,
        snip->replace,
        snip->description,
        snip->tags,
        scope);
}

ExportResult exportAllChangesNix(
    const ResolvedSnapshot &snapshot,
    ExportScope scope) {
    ExportResult res;
    if (!snapshot.overridesValid) {
        res.error = "Runtime overrides are invalid; refusing to export stale state";
        return res;
    }

    const std::string ind = indentPrefix(scope);
    const std::string pref = scopePrefix(scope);
    std::ostringstream os;

    if (snapshot.overrides.settings.enabled.has_value() &&
        *snapshot.overrides.settings.enabled != snapshot.base.settings.enabled) {
        os << ind << pref << "settings.enabled = "
           << (*snapshot.overrides.settings.enabled ? "true" : "false") << ";\n";
    }

    for (const auto &[pid, pov] : snapshot.overrides.profiles) {
        auto bit = snapshot.base.profiles.find(pid);
        if (bit == snapshot.base.profiles.end()) continue;
        const auto &bprof = bit->second;
        auto pEsc = escapeNixString(pid);
        if (!pEsc.ok) return pEsc;

        if (pov.enable.has_value() && *pov.enable != bprof.enable) {
            os << ind << pref << "profiles." << pEsc.nix << ".enable = "
               << (*pov.enable ? "true" : "false") << ";\n";
        }
        if (pov.priority.has_value() && *pov.priority != bprof.priority) {
            os << ind << pref << "profiles." << pEsc.nix << ".priority = "
               << *pov.priority << ";\n";
        }

        for (const auto &[trigger, sov] : pov.snippets) {
            auto tEsc = escapeNixString(trigger);
            if (!tEsc.ok) return tEsc;
            auto bsit = bprof.snippets.find(trigger);

            if (sov.isUpsert()) {
                auto part = exportSnippetDefNix(
                    pid,
                    trigger,
                    sov.enable.value_or(true),
                    *sov.replace,
                    sov.description.value_or(bsit != bprof.snippets.end() ? bsit->second.description : ""),
                    sov.tags.value_or(bsit != bprof.snippets.end() ? bsit->second.tags : std::vector<std::string>{}),
                    scope == ExportScope::Module ? ExportScope::ModuleAttr : scope);
                if (!part.ok) return part;
                if (scope == ExportScope::Module) {
                    // Indent each line of the assignment inside { ... }: { ... }
                    std::istringstream ls(part.nix);
                    std::string line;
                    while (std::getline(ls, line)) {
                        os << ind << line << "\n";
                    }
                } else {
                    os << part.nix;
                }
            } else if (bsit != bprof.snippets.end() && sov.enable.has_value() &&
                       *sov.enable != bsit->second.enable) {
                os << ind << pref << "profiles." << pEsc.nix << ".snippets." << tEsc.nix
                   << ".enable = " << (*sov.enable ? "true" : "false") << ";\n";
            }
        }
    }

    if (scope == ExportScope::Module) {
        res.nix = "{ ... }: {\n" + os.str() + "}\n";
    } else {
        res.nix = os.str();
    }
    res.ok = true;
    return res;
}

} // namespace miniexpand
