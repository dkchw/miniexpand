defaultPackage:
{
  config,
  lib,
  pkgs,
  ...
}:

let
  inherit (lib)
    mkEnableOption
    mkIf
    mkOption
    types
    ;

  cfg = config.programs.miniexpand;

  snippetModule = types.submodule {
    options = {
      enable = mkOption {
        type = types.bool;
        default = true;
        description = "Whether this snippet is enabled.";
      };
      replace = mkOption {
        type = types.str;
        description = "Static replacement text (multiline allowed; no command execution in v1).";
      };
      description = mkOption {
        type = types.str;
        default = "";
        description = "Optional human-readable description shown in lookup and management UI.";
      };
      tags = mkOption {
        type = types.listOf types.str;
        default = [ ];
        description = "Optional search tags for this snippet.";
      };
    };
  };

  profileModule = types.submodule {
    options = {
      enable = mkOption {
        type = types.bool;
        default = true;
        description = "Whether this profile is enabled.";
      };
      priority = mkOption {
        type = types.ints.between (-1000000) 1000000;
        default = 0;
        description = "Resolution priority (higher integer wins; ties break by ascending profile ID).";
      };
      snippets = mkOption {
        type = types.attrsOf snippetModule;
        default = { };
        description = "Snippets keyed by exact literal trigger (including any leading punctuation).";
      };
    };
  };

  presetModule = types.submodule {
    options = {
      profiles = mkOption {
        type = types.listOf types.str;
        default = [ ];
        description = "List of profile IDs enabled when this preset is applied.";
      };
    };
  };

  isValidAsciiId = id: builtins.match "[A-Za-z0-9_-]+" id != null;
  # Nix string literals only support \n, \r, \t escapes; full C0/DEL/C1 control-char and UTF-8
  # validation runs at build time via `miniexpand validate`.
  hasObviousControlChar = s: builtins.match ".*[\n\r\t].*" s != null;

  baseConfigAttr = {
    schemaVersion = 1;
    settings = {
      inherit (cfg.settings)
        enabled
        expansionMode
        confirmKey
        inlineSearchKey
        caseSensitive
        disableDuringComposition
        disableInPasswordFields
        ;
    };
    runtime = {
      inherit (cfg.runtime)
        enable
        persistAcrossReboot
        resetOnHomeManagerSwitch
        warnOnUncommittedChanges
        ;
      recoverySnapshot = {
        inherit (cfg.runtime.recoverySnapshot)
          enable
          maxSnapshots
          ;
      };
    };
    lookup = {
      inherit (cfg.lookup)
        backend
        showDisabled
        showShadowed
        showPreview
        ;
    };
    profiles = lib.mapAttrs (
      _: p: {
        inherit (p) enable priority;
        snippets = lib.mapAttrs (
          _: s: {
            inherit (s)
              enable
              replace
              description
              tags
              ;
          }
        ) p.snippets;
      }
    ) cfg.profiles;
    presets = lib.mapAttrs (_: pr: { inherit (pr) profiles; }) cfg.presets;
  };

  rawConfigJson = pkgs.writeText "miniexpand-config-raw.json" (builtins.toJSON baseConfigAttr);

  # Build-time schema + Unicode case-folding validation so invalid configs fail before switch.
  validatedConfigJson =
    pkgs.runCommand "miniexpand-config.json"
      {
        nativeBuildInputs = [ cfg.package ];
      }
      ''
        miniexpand validate --config ${rawConfigJson}
        cp ${rawConfigJson} "$out"
      '';

  trayArgs =
    lib.optional (!cfg.tray.showPendingIndicator) "--no-pending-indicator"
    ++ lib.optional (!cfg.tray.showNotifications) "--no-notifications";

  trayExecCmd = lib.concatStringsSep " " (
    [ (lib.escapeShellArg "${cfg.package}/bin/miniexpand-tray") ]
    ++ map lib.escapeShellArg trayArgs
  );

  autostartDesktopEntry = pkgs.makeDesktopItem {
    name = "io.github.dkchw.MiniExpand";
    desktopName = "MiniExpand";
    genericName = "Text Expander";
    comment = "Minimalist native Wayland text expander tray";
    exec = trayExecCmd;
    icon = "miniexpand";
    terminal = false;
    categories = [ "Utility" ];
    noDisplay = true;
    extraConfig = {
      X-GNOME-Autostart-enabled = "true";
      StartupNotify = "false";
    };
  };

  autostartDesktopFile = "${autostartDesktopEntry}/share/applications/io.github.dkchw.MiniExpand.desktop";

  useXdgAutostart = cfg.autostart && cfg.tray.enable && cfg.startup.method == "xdg";
  useSystemdService = cfg.autostart && cfg.tray.enable && cfg.startup.method == "systemd";

  allProfileIds = builtins.attrNames cfg.profiles;
  allPresetIds = builtins.attrNames cfg.presets;
  badProfileIds = builtins.filter (id: !isValidAsciiId id) allProfileIds;
  badPresetIds = builtins.filter (id: !isValidAsciiId id) allPresetIds;
  missingPresetRefs = lib.flatten (
    lib.mapAttrsToList (
      presetId: preset:
      map (pid: "${presetId} -> ${pid}") (
        builtins.filter (pid: !builtins.hasAttr pid cfg.profiles) preset.profiles
      )
    ) cfg.presets
  );
  badTriggers = lib.flatten (
    lib.mapAttrsToList (
      pid: prof:
      map (t: "${pid}: ${builtins.toJSON t}") (
        builtins.filter (t: t == "" || hasObviousControlChar t) (builtins.attrNames prof.snippets)
      )
    ) cfg.profiles
  );
in
{
  options.programs.miniexpand = {
    enable = mkEnableOption "MiniExpand native Wayland text expander";

    package = mkOption {
      type = types.package;
      default = defaultPackage pkgs.stdenv.hostPlatform.system;
      defaultText = lib.literalExpression "inputs.miniexpand.packages.\${pkgs.stdenv.hostPlatform.system}.default";
      description = "The MiniExpand package to install.";
    };

    autostart = mkOption {
      type = types.bool;
      default = true;
      description = "Whether to automatically start the MiniExpand tray process when a session starts.";
    };

    startup = {
      method = mkOption {
        type = types.enum [
          "xdg"
          "systemd"
          "manual"
        ];
        default = "xdg";
        description = ''
          How to launch the MiniExpand tray process. "xdg" uses XDG Autostart (default for KDE),
          "systemd" registers a systemd user service bound to graphical-session.target, and
          "manual" generates no automatic startup entry. XDG and systemd are mutually exclusive.
        '';
      };
    };

    tray = {
      enable = mkOption {
        type = types.bool;
        default = true;
        description = "Whether to enable tray autostart/service integration.";
      };
      showPendingIndicator = mkOption {
        type = types.bool;
        default = true;
        description = "Whether the tray icon displays the pending-changes badge (retained even while paused).";
      };
      showNotifications = mkOption {
        type = types.bool;
        default = true;
        description = "Whether best-effort desktop notifications are sent for runtime resets and errors.";
      };
    };

    settings = {
      enabled = mkOption {
        type = types.bool;
        default = true;
        description = "Default global expansion enabled state.";
      };
      expansionMode = mkOption {
        type = types.enum [
          "explicit"
          "automatic"
        ];
        default = "explicit";
        description = ''
          Expansion trigger mode. "explicit" (default) waits for confirmKey; "automatic" expands on
          the last character of a trigger using dual verification (fresh key/IM commit evidence within
          500 ms + exact surrounding-text cursor delta and suffix + bounded in-memory typed buffer).
        '';
      };
      confirmKey = mkOption {
        type = types.str;
        default = "Tab";
        description = "Fcitx5 portable key specification used to confirm explicit expansion.";
      };
      inlineSearchKey = mkOption {
        type = types.str;
        default = "Control+semicolon";
        description = "Fcitx5 portable key specification to open inline candidate search.";
      };
      caseSensitive = mkOption {
        type = types.bool;
        default = true;
        description = "Whether trigger matching is case-sensitive. When false, Unicode case folding is used.";
      };
      disableDuringComposition = mkOption {
        type = types.bool;
        default = true;
        description = "Safety flag: disable expansion during active IME composition or dead-key sequences (must remain true in v1).";
      };
      disableInPasswordFields = mkOption {
        type = types.bool;
        default = true;
        description = "Safety flag: disable expansion in password/sensitive input contexts (must remain true in v1).";
      };
    };

    runtime = {
      enable = mkOption {
        type = types.bool;
        default = true;
        description = "Whether temporary runtime mutations via CLI/tray are permitted.";
      };
      persistAcrossReboot = mkOption {
        type = types.bool;
        default = true;
        description = "Store temporary overrides in XDG_STATE_HOME (true) or XDG_RUNTIME_DIR (false).";
      };
      resetOnHomeManagerSwitch = mkOption {
        type = types.bool;
        default = true;
        description = "Reset temporary runtime overrides on every Home Manager activation (must remain true in v1).";
      };
      warnOnUncommittedChanges = mkOption {
        type = types.bool;
        default = true;
        description = "Warn in tray UI and send best-effort reset notification on Home Manager activation when changes are discarded.";
      };
      recoverySnapshot = {
        enable = mkOption {
          type = types.bool;
          default = false;
          description = ''
            Opt-in: save a private (0700 dir / 0600 file) atomic recovery copy of pending overrides
            under <stateDir>/recovery/ before activation reset clears them. Never loaded as active state.
            If writing fails, the reset aborts and preserves overrides.
          '';
        };
        maxSnapshots = mkOption {
          type = types.ints.between 1 100;
          default = 5;
          description = "Maximum number of private recovery snapshot files retained when enabled.";
        };
      };
    };

    lookup = {
      backend = mkOption {
        type = types.enum [
          "rofi"
          "qt"
        ];
        default = "rofi";
        description = "Default interactive lookup frontend backend.";
      };
      showDisabled = mkOption {
        type = types.bool;
        default = false;
        description = "Include disabled snippets in interactive lookup results.";
      };
      showShadowed = mkOption {
        type = types.bool;
        default = true;
        description = "Include shadowed snippets in interactive lookup results.";
      };
      showPreview = mkOption {
        type = types.bool;
        default = true;
        description = "Show single-line replacement previews in interactive lookup results.";
      };
    };

    profiles = mkOption {
      type = types.attrsOf profileModule;
      default = { };
      description = "Declarative snippet profiles keyed by ASCII ID.";
    };

    presets = mkOption {
      type = types.attrsOf presetModule;
      default = { };
      description = "Named presets specifying sets of enabled profile IDs.";
    };
  };

  config = mkIf cfg.enable {
    assertions = [
      {
        assertion = cfg.settings.disableDuringComposition;
        message = "programs.miniexpand.settings.disableDuringComposition must remain true in v1.";
      }
      {
        assertion = cfg.settings.disableInPasswordFields;
        message = "programs.miniexpand.settings.disableInPasswordFields must remain true in v1.";
      }
      {
        assertion = cfg.runtime.resetOnHomeManagerSwitch;
        message = "programs.miniexpand.runtime.resetOnHomeManagerSwitch must remain true in v1.";
      }
      {
        assertion = badProfileIds == [ ];
        message = "programs.miniexpand.profiles contains invalid profile ID(s): ${lib.concatStringsSep ", " badProfileIds}. Use non-empty ASCII [A-Za-z0-9_-].";
      }
      {
        assertion = badPresetIds == [ ];
        message = "programs.miniexpand.presets contains invalid preset ID(s): ${lib.concatStringsSep ", " badPresetIds}. Use non-empty ASCII [A-Za-z0-9_-].";
      }
      {
        assertion = missingPresetRefs == [ ];
        message = "programs.miniexpand.presets references unknown profile(s): ${lib.concatStringsSep ", " missingPresetRefs}.";
      }
      {
        assertion = badTriggers == [ ];
        message = "programs.miniexpand.profiles contains invalid empty or control-character trigger(s): ${lib.concatStringsSep ", " badTriggers}.";
      }
    ];

    home.packages = [ cfg.package ];

    xdg.configFile."miniexpand/config.json".source = validatedConfigJson;

    # Exclusive startup method: XDG autostart OR systemd user service OR manual (neither).
    xdg.autostart = mkIf useXdgAutostart {
      enable = true;
      entries = [ autostartDesktopFile ];
    };

    systemd.user.services.miniexpand-tray = mkIf useSystemdService {
      Unit = {
        Description = "MiniExpand system tray and management UI";
        PartOf = [ "graphical-session.target" ];
        After = [ "graphical-session.target" ];
      };
      Service = {
        ExecStart = trayExecCmd;
        Restart = "on-failure";
        RestartSec = 2;
      };
      Install = {
        WantedBy = [ "graphical-session.target" ];
      };
    };

    # Reset temporary overrides on EVERY actual Home Manager activation (even identical config hash
    # and rollbacks). Respects DRY_RUN via Home Manager's `run` helper. Note: Home Manager has no
    # universal transactional post-activation rollback callback if a later unrelated DAG entry fails.
    home.activation.miniexpandActivationReset = lib.hm.dag.entryAfter [ "linkGeneration" "onFilesChange" ] ''
      _miniexpand_reset_args=(
        ${lib.escapeShellArg "${cfg.package}/bin/miniexpand"}
        internal activation-reset
        --config ${lib.escapeShellArg "${config.xdg.configHome}/miniexpand/config.json"}
        --state-dir ${lib.escapeShellArg "${config.xdg.stateHome}/miniexpand"}
        ${lib.optionalString (cfg.runtime.warnOnUncommittedChanges && cfg.tray.showNotifications) "--notify"}
      )
      if [[ -n "''${XDG_RUNTIME_DIR:-}" ]]; then
        _miniexpand_reset_args+=(--runtime-dir "$XDG_RUNTIME_DIR")
      fi
      run "''${_miniexpand_reset_args[@]}"
      unset _miniexpand_reset_args
    '';
  };
}
