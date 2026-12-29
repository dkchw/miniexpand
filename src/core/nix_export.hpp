#pragma once

#include "core/resolve.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace miniexpand {

enum class ExportScope {
    ModuleAttr, // programs.miniexpand.profiles."id"... = ...;
    Relative,   // profiles."id"... = ...;
    Module,     // { ... }: {\n  programs.miniexpand....\n}\n
};

struct ExportResult {
    bool ok = false;
    std::string nix;
    std::string error;
};

// Escapes a UTF-8 string into a valid Nix double-quoted string literal (preserving exact whitespace and UTF-8).
// Escapes \, ", \n, \r, \t, and literal ${ as \${. Rejects invalid UTF-8 and unsupported control chars.
ExportResult escapeNixString(std::string_view text);

// Exports a single snippet assignment (temporary upsert or enable override).
// Returns error if snippet identity does not exist or has no valid data.
ExportResult exportSnippetNix(
    const ResolvedSnapshot &snapshot,
    std::string_view profileId,
    std::string_view trigger,
    ExportScope scope);

// Exports a single snippet payload directly (e.g., before/during Save & copy Nix).
ExportResult exportSnippetDefNix(
    std::string_view profileId,
    std::string_view trigger,
    bool enable,
    std::string_view replace,
    std::string_view description,
    const std::vector<std::string> &tags,
    ExportScope scope);

// Exports a profile enable override assignment.
ExportResult exportProfileEnableNix(
    std::string_view profileId,
    bool enable,
    ExportScope scope);

// Exports a profile priority override assignment.
ExportResult exportProfilePriorityNix(
    std::string_view profileId,
    int64_t priority,
    ExportScope scope);

// Exports all pending changed fields (never unrelated defaults, never mkForce).
ExportResult exportAllChangesNix(
    const ResolvedSnapshot &snapshot,
    ExportScope scope);

} // namespace miniexpand
