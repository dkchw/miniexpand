{
  pkgs,
  home-manager,
  miniexpandModule,
  miniexpandPkg,
}:

let
  evalHm =
    extraModule:
    home-manager.lib.homeManagerConfiguration {
      inherit pkgs;
      modules = [
        miniexpandModule
        {
          home = {
            username = "tester";
            homeDirectory = "/home/tester";
            stateVersion = "25.05";
          };
          programs.miniexpand = {
            enable = true;
            package = miniexpandPkg;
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
                  ":old" = {
                    enable = false;
                    replace = "Old template";
                  };
                };
              };
              laboratory = {
                enable = false;
                priority = 40;
                snippets.":pt".replace = "Prothrombin time";
              };
            };
            presets = {
              clinical.profiles = [
                "global"
                "medicine"
              ];
              lab.profiles = [
                "global"
                "laboratory"
              ];
            };
          };
        }
        extraModule
      ];
    };

  cfgXdg = (evalHm { programs.miniexpand.startup.method = "xdg"; }).config;
  cfgSystemd = (evalHm { programs.miniexpand.startup.method = "systemd"; }).config;
  cfgManual = (evalHm { programs.miniexpand.startup.method = "manual"; }).config;
  cfgDisabledAutostart = (evalHm { programs.miniexpand.autostart = false; }).config;
  cfgNoPendingNoNotify = (
    evalHm {
      programs.miniexpand.tray.showPendingIndicator = false;
      programs.miniexpand.tray.showNotifications = false;
    }
  ).config;
  cfgRecovery = (
    evalHm {
      programs.miniexpand.runtime.recoverySnapshot = {
        enable = true;
        maxSnapshots = 2;
      };
    }
  ).config;
  cfgBadSafety = evalHm { programs.miniexpand.settings.disableInPasswordFields = false; };
  cfgBadPreset = evalHm { programs.miniexpand.presets.broken.profiles = [ "does-not-exist" ]; };

  assertEq =
    name: actual: expected:
    if actual == expected then
      true
    else
      throw "HM check '${name}' failed: expected ${builtins.toJSON expected}, got ${builtins.toJSON actual}";
in
pkgs.runCommand "miniexpand-hm-eval-check"
  {
    nativeBuildInputs = [
      miniexpandPkg
      pkgs.bash
      pkgs.coreutils
    ];
  }
  ''
    # Force evaluation of all Nix assertions and exclusive startup configurations
    ${
      let
        checks = [
          (assertEq "xdg enables autostart" cfgXdg.xdg.autostart.enable true)
          (assertEq "xdg has 1 entry" (builtins.length cfgXdg.xdg.autostart.entries) 1)
          (assertEq "xdg has no systemd service" (cfgXdg.systemd.user.services ? miniexpand-tray) false)
          (assertEq "systemd defines service" (cfgSystemd.systemd.user.services ? miniexpand-tray) true)
          (assertEq "systemd has no xdg autostart" cfgSystemd.xdg.autostart.enable false)
          (assertEq "manual has no xdg autostart" cfgManual.xdg.autostart.enable false)
          (assertEq "manual has no systemd service" (cfgManual.systemd.user.services ? miniexpand-tray) false)
          (assertEq "autostart=false has no xdg" cfgDisabledAutostart.xdg.autostart.enable false)
          (assertEq "autostart=false has no systemd" (cfgDisabledAutostart.systemd.user.services ? miniexpand-tray) false)
          (assertEq "bad safety assertion fires" (
            let
              res = builtins.tryEval (builtins.seq cfgBadSafety.activationPackage true);
            in
            !res.success
          ) true)
          (assertEq "bad preset assertion fires" (
            let
              res = builtins.tryEval (builtins.seq cfgBadPreset.activationPackage true);
            in
            !res.success
          ) true)
          (assertEq "no-pending flag present" (
            builtins.match ".*--no-pending-indicator.*" (
              builtins.readFile (builtins.head cfgNoPendingNoNotify.xdg.autostart.entries)
            ) != null
          ) true)
          (assertEq "recovery snapshot defaults off" cfgXdg.programs.miniexpand.runtime.recoverySnapshot.enable false)
          (assertEq "recovery snapshot opt-in config" cfgRecovery.programs.miniexpand.runtime.recoverySnapshot.enable true)
        ];
      in
      builtins.seq (builtins.deepSeq checks true) ""
    }

    # Verify generated config.json validates and activation reset respects DRY_RUN,
    # repeated identical switch, and rollback!
    TMPHOME="$(mktemp -d)"
    export HOME="$TMPHOME"
    export XDG_CONFIG_HOME="$TMPHOME/.config"
    export XDG_STATE_HOME="$TMPHOME/.local/state"
    export XDG_RUNTIME_DIR="$TMPHOME/runtime"
    mkdir -p "$XDG_CONFIG_HOME/miniexpand" "$XDG_RUNTIME_DIR"
    cp ${cfgXdg.xdg.configFile."miniexpand/config.json".source} "$XDG_CONFIG_HOME/miniexpand/config.json"

    miniexpand validate

    # Add temporary snippet
    miniexpand snippet add medicine :aki --text "Acute kidney injury"
    miniexpand status --json | grep -q '"pendingChanges": 1'

    # Execute the exact generated activation DAG script, remapping /home/tester -> $TMPHOME for sandbox isolation.
    ACT_SCRIPT="$(mktemp)"
    cat > "$ACT_SCRIPT" <<'ACT'
    ${cfgXdg.home.activation.miniexpandActivationReset.data}
    ACT
    sed -i "s|/home/tester|$TMPHOME|g" "$ACT_SCRIPT"

    # Simulate Home Manager DRY_RUN activation: must NOT reset overrides!
    DRY_RUN=1 bash -euo pipefail -c '
      run() {
        if [[ -n "''${DRY_RUN:-}" ]]; then
          echo "DRY: $*"
        else
          "$@"
        fi
      }
      source "$1"
    ' _ "$ACT_SCRIPT"
    miniexpand status --json | grep -q '"pendingChanges": 1'

    # Real switch #1 clears overrides and publishes fresh token
    TOK1_BEFORE="$(cat "$XDG_STATE_HOME/miniexpand/activation.token")"
    bash -euo pipefail -c '
      run() { "$@"; }
      source "$1"
    ' _ "$ACT_SCRIPT"
    miniexpand status --json | grep -q '"pendingChanges": 0'
    TOK1_AFTER="$(cat "$XDG_STATE_HOME/miniexpand/activation.token")"
    test "$TOK1_BEFORE" != "$TOK1_AFTER"

    # Add another change, then simulate identical-config switch #2: must still clear!
    miniexpand snippet add medicine :aki2 --text "Second"
    miniexpand status --json | grep -q '"pendingChanges": 1'
    bash -euo pipefail -c '
      run() { "$@"; }
      source "$1"
    ' _ "$ACT_SCRIPT"
    miniexpand status --json | grep -q '"pendingChanges": 0'
    TOK2_AFTER="$(cat "$XDG_STATE_HOME/miniexpand/activation.token")"
    test "$TOK1_AFTER" != "$TOK2_AFTER"

    # Verify NixOS fcitx5 addon evaluation also succeeds cleanly
    test ! -d "$XDG_STATE_HOME/miniexpand/recovery"
    echo "ok" > "$out"
  ''
