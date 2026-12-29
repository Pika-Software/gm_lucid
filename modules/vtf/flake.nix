{
  description = "dw-vtf-wasm: Dreamwork vtf worklet, texture converter (VTF/PNG/JPEG/GIF/WebP) for Garry's Mod's Chromium 86 WebAssembly";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";
    rust-overlay = {
      url = "github:oxalica/rust-overlay";
      inputs.nixpkgs.follows = "nixpkgs";
    };
  };

  outputs = { nixpkgs, rust-overlay, ... }:
    let
      systems = [ "x86_64-linux" "aarch64-linux" "x86_64-darwin" "aarch64-darwin" ];
      forAll = f: nixpkgs.lib.genAttrs systems (system: f (import nixpkgs {
        inherit system;
        overlays = [ rust-overlay.overlays.default ];
      }));
    in {
      devShells = forAll (pkgs: {
        default = pkgs.mkShell {
          packages = [
            # nightly: -Z build-std rebuilds std without reference-types / multivalue for Chromium 86
            (pkgs.rust-bin.selectLatestNightlyWith (t: t.minimal.override {
              extensions = [ "rust-src" "clippy" "rustfmt" ];
              targets = [ "wasm32-unknown-unknown" ];
            }))
            pkgs.wasm-tools
            pkgs.binaryen
            pkgs.nodejs
            pkgs.imagemagick
          ];
        };
      });
    };
}
