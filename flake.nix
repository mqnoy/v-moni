{
  description = "v-moni — Cross-platform GPU-accelerated virtual monitor with interactive viewer & app launcher";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixpkgs-unstable";
    flake-utils.url = "github:numtide/flake-utils";
  };

  outputs =
    {
      self,
      nixpkgs,
      flake-utils,
    }:
    (flake-utils.lib.eachDefaultSystem (
      system:
      let
        pkgs = nixpkgs.legacyPackages.${system};
        linuxBuildInputs = pkgs.lib.optionals pkgs.stdenv.hostPlatform.isLinux [
          pkgs.wlroots
          pkgs.wayland
          pkgs.wayland-protocols
          pkgs.wayland-scanner
          pkgs.libffi
          pkgs.libgbm
          pkgs.libxcb
          pkgs.xcbutilwm
          pkgs.libxkbcommon
          pkgs.pixman
          pkgs.libdrm
          pkgs.mesa
          pkgs.vulkan-headers
          pkgs.vulkan-loader
          pkgs.xwayland
        ];
      in
      {
        packages.default = pkgs.stdenv.mkDerivation {
          pname = "v-moni";
          version = "0.1.0";
          src = ./.;

          nativeBuildInputs = [
            pkgs.cmake
            pkgs.ninja
            pkgs.pkg-config
            pkgs.makeWrapper
          ];

          buildInputs = [
            pkgs.sdl3
            pkgs.nlohmann_json
            pkgs.catch2_3
          ]
          ++ linuxBuildInputs;

          cmakeFlags = [
            "-DVMONI_BUILD_TESTS=ON"
            "-DVMONI_IMGUI_SRC_DIR=${pkgs.imgui.src}"
          ];

          doCheck = true;
          checkPhase = ''
            ctest --output-on-failure
          '';

          postFixup = pkgs.lib.optionalString pkgs.stdenv.hostPlatform.isLinux ''
            wrapProgram $out/bin/vmoni \
              --prefix PATH : ${pkgs.lib.makeBinPath [ pkgs.xwayland ]}
          '';

          meta = with pkgs.lib; {
            description = "Cross-platform GPU-accelerated virtual monitor with interactive viewer";
            license = licenses.mit;
            platforms = platforms.linux ++ platforms.darwin;
            mainProgram = "vmoni";
          };
        };

        devShells.default = pkgs.mkShell {
          nativeBuildInputs = [
            pkgs.cmake
            pkgs.ninja
            pkgs.pkg-config
            pkgs.gdb
          ];

          buildInputs = [
            pkgs.sdl3
            pkgs.nlohmann_json
            pkgs.catch2_3
          ]
          ++ linuxBuildInputs;

          VMONI_IMGUI_SRC_DIR = "${pkgs.imgui.src}";

          shellHook = ''
            echo "v-moni devShell ready (C++20 / CMake / Ninja / SDL3 / Dear ImGui / wlroots / Catch2)"
          '';
        };
      }
    ))
    // {
      nixosModules.default =
        {
          config,
          lib,
          pkgs,
          ...
        }:
        let
          cfg = config.services.v-moni;
        in
        {
          options.services.v-moni = {
            enable = lib.mkEnableOption "v-moni OS Extended Virtual Monitor (VKMS ConfigFS, works on all DEs/WMs)";
            group = lib.mkOption {
              type = lib.types.str;
              default = "video";
              description = "Group allowed to create and destroy VKMS virtual monitors without sudo.";
            };
          };

          config = lib.mkIf cfg.enable {
            boot.kernelModules = [ "vkms" ];
            systemd.services.vmoni-vkms-setup = {
              description = "Grant v-moni group access to VKMS ConfigFS";
              wantedBy = [ "multi-user.target" ];
              after = [ "sys-kernel-config.mount" ];
              serviceConfig = {
                Type = "oneshot";
                RemainAfterExit = true;
                ExecStart = "${pkgs.bash}/bin/bash -c 'mkdir -p /sys/kernel/config/vkms && chgrp ${cfg.group} /sys/kernel/config/vkms && chmod 2775 /sys/kernel/config/vkms'";
              };
            };
          };
        };
    };
}
