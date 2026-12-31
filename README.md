# MiniExpand

A minimalist, native Wayland text expander for Linux and NixOS.

- **One shared C++20 core** (`src/core/`): strict RFC 3629 UTF-8 validation, ICU Unicode full case folding, duplicate-key-rejecting JSON parsing, deterministic profile priority resolution, atomic `flock`-protected state store, `inotify` directory watching, and exact Nix expression export.
- **Native Fcitx5 general addon** (`libminiexpand.so`): **no Qt dependency**, no polling, no synthetic Backspace hacks, no clipboard substitution. Supports both **explicit mode** (`confirmKey`, default `Tab`) and **dual-verified automatic mode** (expands immediately on the final character of a trigger without pressing `Tab` — avoids browser `Tab` conflicts! — requiring both fresh key/IM-commit evidence within 500 ms and corroborating surrounding-text cursor delta + suffix + bounded RAM-only typed buffer). Revalidates focus, capability flags, selection absence, password/sensitive hints, and active composition immediately before acting. Inline search (`Control+semicolon`) revalidates focus, context UUID, sensitive hints, composition, and selection even on mouse clicks.
- **Qt6 system tray & management UI** (`miniexpand-tray`): StatusNotifierItem-compatible tray (`QSystemTrayIcon`), single-instance session D-Bus (`io.github.dkchw.MiniExpand`), 4 distinct tray icon states (`active`, `paused`, `pending`, `paused+pending` with slash + amber dot), Profiles/Snippets/Add tabs, conflict previews, temporary overrides warning banner, individual and bulk **Copy Nix** buttons, Qt lookup dialog fallback, and SVG/PNG app icons rendered from `miniexpand.svg`. Pause labels clearly state `"Pause expansion"` / `"[Expansion paused]"` because manual lookup remains available.
- **Qt-free CLI** (`miniexpand`): fast (<10 ms warm lookup) scriptable management, diffing, Nix export, Rofi lookup (using `-format i` stable integer indexing, zero shell interpolation), doctor diagnostics, and Home Manager activation reset hook.
- **Declarative Nix flake & Home Manager module**: typed options, assertions, build-time config validation, exclusive XDG autostart / systemd user service / manual startup modes, and per-switch activation reset.

No Electron, no network services, no telemetry, no privileged keyboard capture, no database, and no arbitrary snippet command execution.

## Quick Links

- [Installation & Deployment Guide](docs/installation.md)
- [Configuration Reference](docs/configuration.md)

## Quick Build & Check

```sh
nix build tarball+https://github.com/dkchw/miniexpand/archive/refs/tags/v2.1.0.tar.gz
# Or from a local checkout:
nix build "path:$PWD"
nix flake check "path:$PWD"
./result/bin/miniexpand --help
```

## License

Apache License 2.0 — see [LICENSE](LICENSE). The Nix package metadata declares `lib.licenses.asl20`.

## Status & Verification Summary

- **V2 reliability update**: explicit/inline focus, UUID, selection, and mouse-click revalidation; **dual-verified automatic mode** (bounded RAM-only typed buffer, 500 ms expiry, exact cursor delta + suffix match, safe against cursor moves, mouse jumps, paste, undo/redo, focus switches, external IME rewrites, and recursion; never logged or sent anywhere); opt-in private `0700`/`0600` recovery snapshot before reset (`runtime.recoverySnapshot.enable = false` default, bounded retention, aborts reset on snapshot write failure); required Fcitx5 test deps in CMake; strengthened `nixos-fcitx5-eval` verifying wrapped `fcitx5-with-addons` exposes both MiniExpand and a preexisting addon; 4-state tray icon (`active`/`paused`/`pending`/`paused+pending`); clear `"Pause expansion"` labels.
- **Tested (`x86_64-linux`)**: clean Nix build, all 5 required CTest suites (`core_unit`, `nix_export_unit`, `state_concurrency`, `cli_integration`, headless `fcitx5_addon_integration`), Home Manager evaluation + DRY_RUN / repeated-switch activation reset checks, wrapped NixOS `fcitx5-with-addons` evaluation, `ldd` Qt-free checks, live KDE Wayland `miniexpand-tray` startup / D-Bus / StatusNotifierItem / single-instance / clean exit.
- **Unverified / Requires manual host testing**: loading `libminiexpand.so` inside the live KDE Wayland Fcitx5 session (`dkc-nixos`) after system rebuild + relogin, interactive app compatibility matrix (Kate, GTK, Firefox, Chromium, Ghostty, Flatpak, XWayland), Vietnamese Lotus Telex / Mozc / Pinyin / Hangul / German dead keys, MangoWM / QuickShell, and `aarch64-linux`.
