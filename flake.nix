{
  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixpkgs-unstable";

    zmk-nix = {
      url = "github:lilyinstarlight/zmk-nix";
      inputs.nixpkgs.follows = "nixpkgs";
    };
  };

  outputs =
    {
      self,
      nixpkgs,
      zmk-nix,
    }:
    let
      lib = nixpkgs.lib;
      forAllSystems = lib.genAttrs (nixpkgs.lib.attrNames zmk-nix.packages);
    in
    {
      packages = forAllSystems (system:
      let
        sourceFiles = lib.sourceFilesBySuffices self [
          ".c"
          ".h"
          ".board"
          ".cmake"
          ".conf"
          ".defconfig"
          ".dts"
          ".dtsi"
          ".json"
          ".keymap"
          ".overlay"
          ".shield"
          ".yml"
          "_defconfig"
          "CMakeLists.txt"
        ];
        zmk = zmk-nix.legacyPackages.${system};
        board = "nice_nano//zmk";
        # Hash of everything west.yml fetches. Update it whenever a pin changes.
        zephyrDepsHash = "sha256-/lwkexIsKdP+Jg2UgUWMSvknpAzB6sC+Hi+BQBLZwRM=";
        westDeps = (zmk.buildKeyboard {
          name = "firmware-deps";
          src = sourceFiles;
          inherit board zephyrDepsHash;
        }).westDeps;
      in
      rec {
        default = firmware;

        # Release build: both split halves. Use one of the targets below while
        # iterating so Nix only rebuilds the controller being flashed.
        firmware = zmk.buildSplitKeyboard {
          name = "firmware";
          src = sourceFiles;
          inherit board zephyrDepsHash;
          shield = "eyeslash_corne_peripheral_%PART% nice_view_custom";
          inherit westDeps;
          enableZmkStudio = false;
        };

        dongle = zmk.buildKeyboard {
          name = "firmware-dongle";
          src = sourceFiles;
          inherit board zephyrDepsHash;
          shield = "eyeslash_corne_central_dongle dongle_display raw_hid_adapter";
          # Adds the studio-rpc-usb-uart snippet and the protobuf tooling.
          enableZmkStudio = true;
          extraCmakeFlags = [
            "-DCONFIG_ZMK_STUDIO_LOCKING=n"
            # zmk-module-settings-rpc returns a value from a void function and
            # calls an undeclared one. Both are harmless and only warn in ZMK's
            # own toolchain, but GCC 14 and later reject them by default.
            "-DEXTRA_CFLAGS=-Wno-error=return-mismatch -Wno-error=implicit-function-declaration"
          ];
          inherit westDeps;
        };

        left = zmk.buildKeyboard {
          name = "firmware-left";
          src = sourceFiles;
          inherit board zephyrDepsHash;
          shield = "eyeslash_corne_peripheral_left nice_view_custom";
          inherit westDeps;
        };

        right = zmk.buildKeyboard {
          name = "firmware-right";
          src = sourceFiles;
          inherit board zephyrDepsHash;
          shield = "eyeslash_corne_peripheral_right nice_view_custom";
          inherit westDeps;
        };
      });

      devShells = forAllSystems (system: {
        default = zmk-nix.devShells.${system}.default;
      });
    };
}
