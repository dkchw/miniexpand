# MiniExpand

A minimalist, native Wayland text expander for Linux and NixOS.

- **One shared C++20 core** (`src/core/`): strict RFC 3629 UTF-8 validation, ICU Unicode full case folding, duplicate-key-rejecting JSON parsing, deterministic profile priority resolution, atomic `flock`-protected state store, `inotify` directory watching, and exact Nix expression export.
- **Native Fcitx5 general addon** (`libminiexpand.so`): **no Qt dependency**, no polling, no synthetic Backspace hacks, no clipboard substitution. Uses native `deleteSurroundingText` + `commitString` in UCS-4 code-point units, strictly gated by capability flags, selection absence, password/sensitive hints, and active IME composition checks.
- **Qt6 system tray & management UI** (`miniexpand-tray`): StatusNotifierItem-compatible tray (`QSystemTrayIcon`), single-instance session D-Bus (`io.github.dkchw.MiniExpand`), Profiles/Snippets/Add tabs, conflict previews, temporary overrides warning banner, individual and bulk **Copy Nix** buttons, Qt lookup dialog fallback, and SVG/PNG app icons rendered from `miniexpand.svg`.
- **Qt-free CLI** (`miniexpand`): fast (<10 ms warm lookup) scriptable management, diffing, Nix export, Rofi lookup (using `-format i` stable integer indexing, zero shell interpolation), doctor diagnostics, and Home Manager activation reset hook.
- **Declarative Nix flake & Home Manager module**: typed options, assertions, build-time config validation, exclusive XDG autostart / systemd user service / manual startup modes, and per-switch activation reset.

No Electron, no network services, no telemetry, no privileged keyboard capture, no database, and no arbitrary snippet command execution.

## Quick Links

- [Installation & Deployment Guide](docs/installation.md)
- [Configuration Reference](docs/configuration.md)

## Quick Build & Check

```sh
nix build github:dkchw/miniexpand/v1.0.0
# Or from a local checkout:
nix build
nix flake check
./result/bin/miniexpand --help
```

## License

Apache License 2.0 — see [LICENSE](LICENSE). The Nix package metadata declares `lib.licenses.asl20`.

## Status & Verification Summary

- **Tested (`x86_64-linux`)**: clean Nix build, all 5 CTest suites (`core_unit`, `nix_export_unit`, `state_concurrency`, `cli_integration`, headless `fcitx5_addon_integration` inside Fcitx5 5.1.25), Home Manager evaluation + DRY_RUN / repeated-switch activation reset checks, NixOS `i18n.inputMethod.fcitx5.addons` evaluation, `ldd` Qt-free checks, live KDE Wayland `miniexpand-tray` startup / D-Bus / StatusNotifierItem / single-instance / clean exit, and warm lookup + idle CPU/RSS measurements.
- **Unverified / Requires manual host testing**: loading `libminiexpand.so` inside the live KDE Wayland Fcitx5 session after system rebuild + relogin, interactive app compatibility matrix (Vietnamese Telex, German layout, CJK preedit, dead keys, Firefox, Chromium, terminal, XWayland), MangoWM / QuickShell, and `aarch64-linux`.
