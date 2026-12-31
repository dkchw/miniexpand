# MiniExpand — Installation and Deployment Guide

> This repository uses SHA-256 Git IDs. Nix 2.35.6 expects SHA-1 IDs for GitHub flake references. Use the release archive below or `tarball+https://github.com/dkchw/miniexpand/archive/refs/heads/main.tar.gz` to track main.

## 1. Developer Build

On NixOS with flakes enabled:

```sh
nix develop "path:$PWD"
cmake -S . -B build -G Ninja
cmake --build build
ctest --test-dir build --output-on-failure
```

Full reproducible Nix package build and verification:

```sh
nix build "path:$PWD"
nix flake check "path:$PWD"
./result/bin/miniexpand --help
```

Package layout in `./result`:
- `bin/miniexpand` — Qt-free CLI (wrapped with `--suffix PATH` for `wl-copy`, `rofi`, and `notify-send`)
- `bin/miniexpand-tray` — Qt6 system tray & management UI (wrapped via `wrapQtApp` only)
- `lib/fcitx5/libminiexpand.so` — native Fcitx5 addon (**no Qt dependency**)
- `share/fcitx5/addon/miniexpand.conf` — Fcitx5 addon metadata (`Category=Module`, `OnDemand=False`, `0=core:<built version>`)
- `share/applications/io.github.dkchw.MiniExpand.desktop` — desktop entry referencing `Icon=miniexpand`
- `share/icons/hicolor/scalable/apps/{miniexpand,io.github.dkchw.MiniExpand}.svg`
- `share/icons/hicolor/scalable/status/miniexpand{,-paused,-pending}-symbolic.svg`
- `share/icons/hicolor/{16,24,32,48,64,128,256,512}x.../apps/{miniexpand,io.github.dkchw.MiniExpand}.png`

The `aarch64-linux` output is declared in `flake.nix`, but only `x86_64-linux` has been built and tested.

## 2. Add Flake Input to Existing NixOS Configuration

Merge into your existing flake, **always** following your host `nixpkgs` so Fcitx5 and Qt6 plugin ABIs match your desktop session:

```nix
inputs.miniexpand = {
  url = "tarball+https://github.com/dkchw/miniexpand/archive/refs/tags/v2.1.0.tar.gz";
  inputs.nixpkgs.follows = "nixpkgs";
};
```

> **Important (ABI matching):** Running `miniexpand-tray` built against a different Qt6 minor/patch version than the host session's `QT_PLUGIN_PATH` (for example `union`/`breeze` style plugins) can crash `QApplication`. Using `inputs.nixpkgs.follows = "nixpkgs"` ensures both Fcitx5 and Qt6 plugins match your host cleanly.

Pass `inputs` through your existing `specialArgs` and `home-manager.extraSpecialArgs` as needed.

## 3. NixOS System Integration

Verified against pinned `nixpkgs-unstable` (`i18n.inputMethod.type` accepts `"fcitx5"`, `i18n.inputMethod.fcitx5.addons` is `list of package`):

```nix
{ pkgs, inputs, ... }:
{
  i18n.inputMethod = {
    enable = true;
    type = "fcitx5";
    fcitx5.addons = [
      inputs.miniexpand.packages.${pkgs.stdenv.hostPlatform.system}.default
    ];
  };
}
```

Merge with existing addons (e.g., `fcitx5-lotus`, `fcitx5-mozc`, `fcitx5-hangul`) rather than replacing the list. Do not start a second input method daemon.

## 4. Home Manager Integration

```nix
{ inputs, ... }:
{
  imports = [ inputs.miniexpand.homeManagerModules.default ];

  programs.miniexpand = {
    enable = true;
    autostart = true;
    startup.method = "xdg";
    tray.enable = true;
    profiles.global = {
      enable = true;
      priority = 100;
      snippets.":hello".replace = "Hello!";
    };
  };
}
```

Rebuild using your existing workflow:

- Integrated HM: `sudo nixos-rebuild switch --flake .#HOST`
- Standalone HM: rebuild system first to expose the Fcitx5 addon, then `home-manager switch --flake .#USER`

First addon installation or Fcitx5 ABI upgrade may require logging out and back in. Ordinary snippet and override changes hot-reload over `inotify` without restarting Fcitx5.

`home-manager build` and `home-manager switch --dry-run` do **not** reset temporary runtime overrides. Every real activation (including identical-config switches and rollbacks) runs `home.activation.miniexpandActivationReset` after `linkGeneration` and `onFilesChange`.

> **Activation & Recovery:** Home Manager has no universal transactional rollback callback. If an unrelated DAG entry running *after* `miniexpandActivationReset` fails, temporary runtime overrides may already have been cleared. Always run `miniexpand diff` or `miniexpand export --format nix --module` before switching. Optionally opt into `programs.miniexpand.runtime.recoverySnapshot.enable = true;` (disabled by default) to write private (`0700`/`0600`) bounded recovery snapshots before resets; if writing fails, the reset aborts safely before clearing overrides.

> **Direct NixOS registration (no NixOS module required):** MiniExpand intentionally exports `packages.<system>.default` (combined package) and `homeManagerModules.default` — there is no NixOS module. Register the package directly in `i18n.inputMethod.fcitx5.addons`, preserving all existing addons (Lotus, Mozc, Chinese, Hangul) and keeping `services.fcitx5-lotus` / `keyd` / Stylix / Plasma Manager untouched.

> **Before switching on `dkc-nixos`:** always run `nix build '.#nixosConfigurations.dkc-nixos.config.system.build.toplevel' --out-link result-miniexpand-system` and `home-manager build --flake '.#dkchw@dkc-nixos'` first, verify `i18n.inputMethod.fcitx5.addons` contains MiniExpand AND existing addons, and log out/in after activation instead of running `fcitx5 -r`.

> **Permanent snippet removal:** exporting Nix only produces additive assignments/overrides. To delete a permanent snippet from Nix config, remove it from its original Nix source file (or disable it with `enable = false;`).

## 5. KDE Wayland Setup

1. Verify Fcitx5 already works normally before installing MiniExpand (keep Fcitx5 selected in KDE System Settings → Virtual Keyboard).
2. Rebuild system + Home Manager, then log out and back in after the first addon installation.
3. Run `miniexpand doctor` and `miniexpand status` to confirm config validation, state permissions (`0700`/`0600`), and addon discovery.
4. Confirm the tray icon appears via XDG Autostart (`io.github.dkchw.MiniExpand.desktop`). Adjust Plasma System Tray visibility if hidden. Left click toggles the management window; closing hides it to the tray without exiting.
5. Configure KDE global shortcuts separately (MiniExpand never edits compositor config):
   - e.g. `Super+Shift+Space` → `miniexpand lookup`
   - optional → `miniexpand manage`
6. Test `:hello` followed by `Tab` in a supported text field (Qt/GTK editor), then test Vietnamese Telex / German dead keys / CJK preedit to verify composition is undisturbed. In unsupported clients, `Tab` is left untouched; use `Control+semicolon` (inline search) or `miniexpand lookup` (Rofi/Qt clipboard fallback).

## 6. MangoWM Migration

Keep the same Home Manager module, package, and snippet definitions:

- Configure MangoWM's input-method protocol support and Fcitx5 startup according to MangoWM's documentation.
- Provide a StatusNotifierItem host (e.g., QuickShell) and notification daemon if desired.
- If XDG autostart is not processed, set `startup.method = "manual"` and start `miniexpand tray` once in your session startup, **or** set `startup.method = "systemd"` when `graphical-session.target` is properly managed. Never enable both.
- `miniexpand manage` works even without a tray host (falls back to a normal window that exits on close).
- Bind `miniexpand lookup` / `miniexpand manage` in MangoWM's configuration.

**MangoWM status:** Unverified (not tested on a MangoWM session).

## 7. Daily Operations

```sh
miniexpand status
miniexpand lookup
miniexpand lookup --backend qt
miniexpand manage
miniexpand manage --tab add
miniexpand diff
miniexpand export --format nix --module > ~/miniexpand-pending.nix
miniexpand export --format nix --profile medicine --trigger :aki
```

Explicit exported files are outside the runtime reset lifecycle. Copying Nix never marks a temporary change permanent.

## 8. Updates, Rollback, and Removal

- Update input: `nix flake update miniexpand` (after exporting any pending runtime changes).
- Rollback via normal NixOS/HM generation rollback; activation resets runtime overrides and issues a fresh activation token.
- Removal: set `programs.miniexpand.enable = false`, remove the package from `i18n.inputMethod.fcitx5.addons`, rebuild, and log out/in if needed. Optionally remove `~/.local/state/miniexpand`.

## 9. Troubleshooting

- **No tray icon:** check `DBUS_SESSION_BUS_ADDRESS`, SNI tray host, XDG autostart entry (or `journalctl --user -u miniexpand-tray` in systemd mode), and `miniexpand manage`.
- **No expansion:** check `miniexpand status`, active profile/priority, pause state, exact trigger, `miniexpand doctor`, and whether the client exposes `SurroundingText` without selection or password hints.
- **Qt style crash when launching `./result/bin/miniexpand-tray` manually on mismatched nixpkgs:** follow host `nixpkgs` via `inputs.nixpkgs.follows = "nixpkgs"`, or test with `env -u QT_PLUGIN_PATH -u NIXPKGS_QT6_QML_IMPORT_PATH ./result/bin/miniexpand-tray`.
- **IME interference:** run `miniexpand pause` immediately; report toolkit, frontend, IME, preedit state, and minimal non-sensitive reproduction steps.
- **Addon not discovered:** confirm package is in `i18n.inputMethod.fcitx5.addons` and `miniexpand.conf` `core:<version>` matches host Fcitx5.
- **Export syntax/merge errors:** verify complete exported module with `nix-instantiate --parse <file>`, then merge leaves with existing profile/snippet definitions rather than duplicating keys.
- **No clipboard:** check `wl-copy` and compositor clipboard support; fallback to `miniexpand get TRIGGER` or `miniexpand lookup --stdout`.

## 10. Compatibility Verification Matrix

| Environment / Feature | Status |
|---|---|
| `x86_64-linux` Nix build & CTest (5/5 suites) | Verified |
| `aarch64-linux` Nix build | Unverified |
| Headless Fcitx5 5.1.25 addon (`libminiexpand.so`, explicit Tab, combining marks, unfocused/Ctrl+Tab/Shift+Tab/selection/password/preedit/missing-cap guards, inline search + mouse selection revalidation + focusOut cancel, pause preserves inline search, dual-verified automatic mode incl. batched echo, BackSpace recovery, recursion guard, paste/cursor-jump/missing-cap/external-delete safety) | Verified |
| Wrapped NixOS `fcitx5-with-addons` check (exact membership of MiniExpand + preexisting addon fixture + exposed `.so`/`.conf`) | Verified |
| Live KDE Wayland `miniexpand-tray` (SNI, D-Bus `io.github.dkchw.MiniExpand`, single-instance forwarding, clean exit) | Verified |
| Live KDE Wayland Fcitx5 native expansion (Qt/GTK/Firefox/Chromium/terminal/XWayland) | Unverified — requires system rebuild + relogin |
| Vietnamese Telex (`fcitx5-lotus`), German layout / dead keys, CJK preedit live coexistence | Unverified — manual test required |
| MangoWM / QuickShell | Unverified — manual test required |
