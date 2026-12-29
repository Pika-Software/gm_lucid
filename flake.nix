{
  description = "The native module of Dreamwork for Garry's Mod and its WebAssembly modules";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";
    rust-overlay = {
      url = "github:oxalica/rust-overlay";
      inputs.nixpkgs.follows = "nixpkgs";
    };
    # The patched wamrc for the .aot files. They depend on the exact WAMR of gm_wasm, so it keeps its own nixpkgs.
    gm_wasm.url = "github:unknown-gd/gm_wasm";
    # Steam Audio and its pinned dependencies need a CMake before 4.
    nixpkgs-cmake3.url = "github:NixOS/nixpkgs/f4b140d5b253f5e2a1ff4e5506edbf8267724bde";
    steam-audio = {
      url = "github:ValveSoftware/steam-audio/v4.8.1";
      flake = false;
    };
  };

  outputs =
    { nixpkgs, rust-overlay, gm_wasm, nixpkgs-cmake3, steam-audio, ... }:
    let
      system = "x86_64-linux";
      pkgs = nixpkgs.legacyPackages.${system};
      # One toolchain for all Rust modules. -Z build-std needs nightly: the ready standard library has features that the
      # Chromium 86 of the game does not know.
      rust = (pkgs.extend rust-overlay.overlays.default).rust-bin.nightly."2025-07-01".minimal.override {
        extensions = [ "rust-src" "rustfmt" "clippy" ];
        targets = [ "wasm32-unknown-unknown" "wasm32v1-none" ];
      };
    in
    {
      devShells.${system} = {
        # the native module
        default = pkgs.mkShell {
          packages = with pkgs; [ cmake ninja patchelf clang-tools openssl (python3.withPackages (ps: [ ps.websockets ])) nodejs ];
          # the game brings its own libraries, no paths of the Nix store in the module
          NIX_DONT_SET_RPATH = "1";
          # the runtimes of the sanitizers
          LD_LIBRARY_PATH = pkgs.lib.makeLibraryPath [ pkgs.stdenv.cc.cc.lib ];
        };

        # Windows code from Linux: cmake --preset mingw64
        windows = pkgs.pkgsCross.mingwW64.mkShell {
          nativeBuildInputs = with pkgs; [ cmake ninja ];
        };

        # modules/{compress,crypto,procedural,shadercompiler,vtf}
        wasm = pkgs.mkShell {
          packages = with pkgs; [
            rust
            # unwrapped: the wrapper adds flags of the host that break --target=wasm32
            llvmPackages.clang-unwrapped
            llvmPackages.lld
            emscripten
            cmake
            ninja
            flex
            bison
            wabt
            wasm-tools
            binaryen
            nodejs
            git
            curl
            imagemagick
          ];
          WAMRC = "${gm_wasm.packages.${system}.wamrc}/bin/wamrc";
        };

        # modules/steamaudio
        steamaudio = pkgs.mkShell {
          packages = with pkgs; [
            emscripten
            nixpkgs-cmake3.legacyPackages.${system}.cmake
            ninja
            python3
            git
            gnumake
            gnupatch
            nodejs
            wabt
          ];
          STEAM_AUDIO_SOURCE = steam-audio;
        };
      };
    };
}
