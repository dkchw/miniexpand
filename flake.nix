{
  description = "MiniExpand — minimalist native Wayland text expander for Linux and NixOS";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixpkgs-unstable";
    home-manager = {
      url = "github:nix-community/home-manager";
      inputs.nixpkgs.follows = "nixpkgs";
    };
  };

  outputs =
    {
      self,
      nixpkgs,
      home-manager,
    }:
    let
      supportedSystems = [
        "x86_64-linux"
        "aarch64-linux"
      ];
      forAllSystems = nixpkgs.lib.genAttrs supportedSystems;
      pkgsFor = system: nixpkgs.legacyPackages.${system};
      mkMiniExpand = system: (pkgsFor system).callPackage ./nix/package.nix { };
      hmModule = import ./nix/home-manager.nix mkMiniExpand;
    in
    {
      packages = forAllSystems (
        system:
        let
          pkg = mkMiniExpand system;
        in
        {
          default = pkg;
          miniexpand = pkg;
        }
      );

      overlays.default = final: prev: {
        miniexpand = final.callPackage ./nix/package.nix { };
      };

      homeManagerModules = {
        default = hmModule;
        miniexpand = hmModule;
      };

      devShells = forAllSystems (
        system:
        let
          pkgs = pkgsFor system;
        in
        {
          default = pkgs.mkShell {
            inputsFrom = [ (mkMiniExpand system) ];
            packages = with pkgs; [
              cmake
              ninja
              pkg-config
              librsvg
              wl-clipboard
              rofi
              libnotify
              dbus
              gdb
              clang-tools
            ];
            shellHook = ''
              echo "MiniExpand devShell ready. Build with: cmake -S . -B build -G Ninja && cmake --build build && ctest --test-dir build --output-on-failure"
            '';
          };
        }
      );

      checks = forAllSystems (
        system:
        let
          pkgs = pkgsFor system;
          pkg = mkMiniExpand system;
          nixosEval = nixpkgs.lib.nixosSystem {
            inherit system;
            modules = [
              {
                system.stateVersion = "25.05";
                boot.loader.systemd-boot.enable = true;
                fileSystems."/" = {
                  device = "/dev/null";
                  fsType = "ext4";
                };
                i18n.inputMethod = {
                  enable = true;
                  type = "fcitx5";
                  fcitx5.addons = [ pkg ];
                };
              }
            ];
          };
        in
        {
          build = pkg;
          hm-eval = import ./tests/hm_eval.nix {
            inherit pkgs home-manager;
            miniexpandModule = hmModule;
            miniexpandPkg = pkg;
          };
          nixos-fcitx5-eval =
            pkgs.runCommand "miniexpand-nixos-eval-check"
              {
                addonsCount = builtins.length nixosEval.config.i18n.inputMethod.fcitx5.addons;
              }
              ''
                test "$addonsCount" -ge 1
                echo "ok" > "$out"
              '';
        }
      );
    };
}
