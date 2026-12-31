# MiniExpand — Configuration Reference

This document matches the implemented Home Manager module ([nix/home-manager.nix](../nix/home-manager.nix)), core schema ([src/core/config.cpp](../src/core/config.cpp)), CLI ([src/cli/main.cpp](../src/cli/main.cpp)), and Nix exporter ([src/core/nix_export.cpp](../src/core/nix_export.cpp)).

## 1. Complete Example

```nix
{ ... }:
{
  programs.miniexpand = {
    enable = true;
    autostart = true;
    startup.method = "xdg";
    tray = {
      enable = true;
      showPendingIndicator = true;
      showNotifications = true;
    };
    settings = {
      enabled = true;
      expansionMode = "explicit";
      confirmKey = "Tab";
      inlineSearchKey = "Control+semicolon";
      caseSensitive = true;
      disableDuringComposition = true;
      disableInPasswordFields = true;
    };
    runtime = {
      enable = true;
      persistAcrossReboot = true;
      resetOnHomeManagerSwitch = true;
      warnOnUncommittedChanges = true;
    };
    lookup = {
      backend = "rofi";
      showDisabled = false;
      showShadowed = true;
      showPreview = true;
    };
    profiles = {
      global = {
        enable = true;
        priority = 100;
        snippets.":ae".replace = "ä";
      };
      medicine = {
        enable = true;
        priority = 80;
        snippets = {
          ":pt".replace = "Patient";
          ":dka" = {
            replace = "Diabetic ketoacidosis";
            description = "DKA";
            tags = [ "endocrinology" ];
          };
          ":hpi".replace = "History of present illness";
          ":old" = {
            enable = false;
            replace = "Old template";
          };
        };
      };
      german = {
        enable = true;
        priority = 60;
        snippets.":mfg".replace = "Mit freundlichen Grüßen";
      };
      laboratory = {
        enable = false;
        priority = 40;
        snippets.":pt".replace = "Prothrombin time";
      };
      personal = {
        enable = true;
        priority = 10;
        snippets.":sig".replace = "Mit freundlichen Grüßen\nLudwig";
      };
    };
    presets = {
      clinical.profiles = [ "global" "medicine" ];
      germanStudy.profiles = [ "global" "german" ];
      laboratory.profiles = [ "global" "laboratory" ];
    };
  };
}
```

## 2. Option Schema and Defaults

| Option relative to `programs.miniexpand` | Type | Default |
|---|---|---|
| `enable` | `bool` | `false` |
| `package` | `package` | flake package |
| `autostart` | `bool` | `true` |
| `startup.method` | `enum "xdg" "systemd" "manual"` | `"xdg"` |
| `tray.enable` | `bool` | `true` |
| `tray.showPendingIndicator` | `bool` | `true` |
| `tray.showNotifications` | `bool` | `true` |
| `settings.enabled` | `bool` | `true` |
| `settings.expansionMode` | `enum "explicit" "automatic"` | `"explicit"` |
| `settings.confirmKey` | `str` | `"Tab"` |
| `settings.inlineSearchKey` | `str` | `"Control+semicolon"` |
| `settings.caseSensitive` | `bool` | `true` |
| `settings.disableDuringComposition` | `bool` (asserted `true` in v1) | `true` |
| `settings.disableInPasswordFields` | `bool` (asserted `true` in v1) | `true` |
| `runtime.enable` | `bool` | `true` |
| `runtime.persistAcrossReboot` | `bool` | `true` |
| `runtime.resetOnHomeManagerSwitch` | `bool` (asserted `true` in v1) | `true` |
| `runtime.warnOnUncommittedChanges` | `bool` | `true` |
| `runtime.recoverySnapshot.enable` | `bool` | `false` |
| `runtime.recoverySnapshot.maxSnapshots` | `ints.between 1 100` | `5` |
| `lookup.backend` | `enum "rofi" "qt"` | `"rofi"` |
| `lookup.showDisabled` | `bool` | `false` |
| `lookup.showShadowed` | `bool` | `true` |
| `lookup.showPreview` | `bool` | `true` |
| `profiles` | `attrsOf profile submodule` | `{}` |
| `profiles.<ID>.enable` | `bool` | `true` |
| `profiles.<ID>.priority` | `ints.between (-1000000) 1000000` | `0` |
| `profiles.<ID>.snippets` | `attrsOf snippet submodule` | `{}` |
| `profiles.<ID>.snippets.<TRIGGER>.enable` | `bool` | `true` |
| `profiles.<ID>.snippets.<TRIGGER>.replace` | `str` (required) | none |
| `profiles.<ID>.snippets.<TRIGGER>.description` | `str` | `""` |
| `profiles.<ID>.snippets.<TRIGGER>.tags` | `listOf str` | `[]` |
| `presets.<ID>.profiles` | `listOf str` | `[]` |

### Implementation Notes
- **`tray.showPendingIndicator` / `tray.showNotifications`**: passed to the generated autostart/systemd launcher as `--no-pending-indicator` / `--no-notifications` (and `--notify` on the HM activation reset hook) so `config.json` keeps the exact schema in section 7.
- **Validation**: build-time Home Manager assertions check safety flags, ASCII IDs (`[A-Za-z0-9_-]+`), preset references, and obvious trigger control characters; `miniexpand validate` also runs at build time to enforce strict RFC 3629 UTF-8, full C0/DEL/C1 control-character rejection, duplicate JSON key rejection, and ICU Unicode case-folding collision detection.
- **`runtime.enable = false`**: disables CLI and tray mutations while preserving lookup and status inspection.
- **`runtime.persistAcrossReboot = false`**: stores overrides in `$XDG_RUNTIME_DIR/miniexpand/` instead of `$XDG_STATE_HOME/miniexpand/`. If `XDG_RUNTIME_DIR` is unset, runtime mutations refuse with an error instead of falling back to `/tmp`.
- **`expansionMode = "automatic"`** (dual-verified, no `Tab` needed — avoids browser `Tab` conflicts): expands immediately when the final character of an active trigger is typed, requiring **both** (1) fresh keystroke or IM-commit evidence within 500 ms (cleared immediately on navigation keys, `Ctrl`/`Alt`/`Super` shortcuts such as paste/undo/redo, focus loss, reset, IM switch, password/sensitive hints, external `deleteSurroundingText`, pause, or reload) **and** (2) corroborating `SurroundingTextUpdated` with exact cursor delta, exact suffix match, and matching bounded RAM-only `typedBuffer` (capped to `2 × longest active trigger`, never logged or persisted, never leaves the process). BackSpace during trigger entry recovers cleanly. Disabled safely on XIM or clients lacking `SurroundingText`. Note: avoid overlapping prefix triggers (e.g., `:dka` and `:dka2`) in automatic mode because `:dka` expands as soon as `a` is typed; use distinct triggers or closing delimiters (e.g., `:dka;`), or use `"explicit"` mode with a non-`Tab` `confirmKey`.
- **`runtime.recoverySnapshot`**: disabled by default (`enable = false`). When opted in, activation reset writes a private atomic copy (`<stateDir>/recovery/`, mode `0700` dir / `0600` file, bounded to `maxSnapshots` files) **before** clearing `overrides.json` or rotating `activation.token`. Recovery files are never loaded as active state. If writing the recovery snapshot fails, the reset aborts and leaves existing overrides and token intact.
- **Explicit suffix matching & non-atomicity**: explicit mode matches exact trigger suffixes immediately before the cursor (punctuation-prefixed triggers such as `:dka` work anywhere; suffix matches inside words are permitted for backward compatibility). Native `deleteSurroundingText` and `commitString` are separate frontend requests and are **not guaranteed atomic** across all Wayland/X11 clients.
- **Pause semantics**: pausing stops native text expansion only; manual lookup (`miniexpand lookup`, `get`, `copy`, and inline search) remains available, so tray labels read `"Pause expansion"` / `"[Expansion paused]"`.

## 3. Modular Profiles

```nix
# home.nix
{ ... }: {
  imports = [
    ./miniexpand/medicine.nix
    ./miniexpand/german.nix
  ];
}
```

```nix
# miniexpand/medicine.nix
{ ... }: {
  programs.miniexpand.profiles.medicine = {
    enable = true;
    priority = 80;
    snippets.":dka".replace = "Diabetic ketoacidosis";
  };
}
```

Define each scalar leaf once. Do not blindly append duplicate assignments to existing definitions.

## 4. Temporary Changes and Direct Copy to Nix

- In the tray management window (**Add** tab), choose a profile, trigger, optional description, and multiline replacement, then click **Save temporary** or **Save & copy Nix**.
- Every temporary row in **Snippets** provides prominent **Copy Nix** and **Copy text** buttons.
- **Copy Nix** produces raw valid Nix with no Markdown fences:
  - Module attribute assignment (default):
    ```nix
    programs.miniexpand.profiles."medicine".snippets.":aki" = {
      enable = true;
      replace = "Acute kidney injury";
    };
    ```
  - Relative assignment (inside `programs.miniexpand = { ... };`):
    ```nix
    profiles."medicine".snippets.":aki" = {
      enable = true;
      replace = "Acute kidney injury";
    };
    ```
  - Bulk module export (**Export All** → full module or `miniexpand export --format nix --module`):
    ```nix
    { ... }: {
      programs.miniexpand.profiles."medicine".priority = 90;
      programs.miniexpand.profiles."german".enable = false;
      programs.miniexpand.profiles."medicine".snippets.":aki" = {
        enable = true;
        replace = "Acute kidney injury";
      };
    }
    ```
- Only changed leaves are exported (never unrelated defaults, never `mkForce`).
- Copying never marks a change permanent; only merging into your Nix config preserves it across the next Home Manager activation.
- Empty replacements require explicit confirmation (`--allow-empty` in CLI or confirmation dialog in tray).

## 5. Escaping and Multiline

The exporter emits double-quoted Nix strings (never indented `''...''` strings) to preserve whitespace and trailing newlines verbatim:
- Escapes `\`, `"`, `\n`, `\r`, `\t`, and literal `${` as `\${`.
- Preserves UTF-8 verbatim (umlauts, Vietnamese diacritics, CJK, emoji).
- Rejects invalid UTF-8 and unsupported control characters instead of emitting invalid Nix.

## 6. CLI Reference

```sh
miniexpand status [--json]
miniexpand pause
miniexpand resume
miniexpand profile list [--json]
miniexpand profile enable <ID>
miniexpand profile disable <ID>
miniexpand profile priority <ID> <INT>
miniexpand preset list [--json]
miniexpand preset apply <ID>
miniexpand snippet list [--all] [--json]
miniexpand snippet add <PROFILE> <TRIGGER> [--text TEXT | --stdin] [--description DESC] [--replace] [--allow-empty]
miniexpand snippet enable <PROFILE> <TRIGGER>
miniexpand snippet disable <PROFILE> <TRIGGER>
miniexpand snippet remove <PROFILE> <TRIGGER>   # temporary only
miniexpand get <TRIGGER>
miniexpand copy <TRIGGER>
miniexpand search <QUERY> [--all] [--json]
miniexpand lookup [--backend rofi|qt] [--stdout]
miniexpand tray
miniexpand manage [--tab profiles|snippets|add]
miniexpand diff [--json]
miniexpand export [--format nix] [--profile <ID> --trigger <TRIGGER>] [--module | --relative] [--output PATH]
miniexpand reset [--yes] [--keep-recovery [MAX]]
miniexpand validate [--config PATH]
miniexpand doctor [--json]
miniexpand internal activation-reset [--config PATH] [--state-dir DIR] [--runtime-dir DIR] [--notify] [--keep-recovery [MAX]]
```

Exit codes: `0` success, `1` runtime failure, `2` usage/config/validation error, `3` not found. Machine output goes to `stdout`; diagnostics go to `stderr`.

## 7. Runtime JSON and State Files

Base config (HM-managed symlink, immutable): `$XDG_CONFIG_HOME/miniexpand/config.json` (default `~/.config/miniexpand/config.json`).

Runtime state directory (mode `0700`): `$XDG_STATE_HOME/miniexpand/` (or `$XDG_RUNTIME_DIR/miniexpand/` when `persistAcrossReboot = false`):
- `overrides.json` (mode `0600`) — `schemaVersion: 1`, `activationToken`, `revision`, optional `settings.enabled`, optional `activePreset`, and `profiles` overrides.
- `activation.token` (mode `0600`) — active opaque token published atomically under `state.lock` on Home Manager activation reset; mismatched `overrides.json` tokens fail closed to the base config.
- `state.lock` (mode `0600`) — advisory `flock` lock shared by all writers and readers (CLI, tray, Fcitx5 addon, HM reset).

No typed text, surrounding text, inline search query, or replacement content is logged anywhere. Never store passwords or patient identifiers in Nix snippets.

## 8. Scope and Limitations

- Static replacements only in v1 (no date variables, cursor placeholders, or command execution).
- Rofi lookup copies selected replacement via `wl-copy`; paste manually.
- Inline Fcitx5 candidate search (`Control+semicolon`) commits directly via `commitString`.
- Password/sensitive field detection relies on client-reported Fcitx5 capability flags (best effort, not a universal guarantee).
- Tray popup placement is compositor-controlled on Wayland; clicking the tray icon toggles a compact window.
- Home Manager activation has no universal post-failure rollback callback (see installation guide §4).
