{
  description = "Dreamwork crypto worklet (Argon2, scrypt, AES, X25519/Ed25519, RSA) for Garry's Mod's Chromium 86 WebAssembly";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";
    # Patched wamrc for crypto.aot; AOT code depends on gm_wasm's exact WAMR version.
    # Not following our nixpkgs, so the .aot is built exactly as gm_wasm builds it.
    gm_wasm.url = "github:unknown-gd/gm_wasm";
  };

  outputs = { nixpkgs, gm_wasm, ... }:
    let
      systems = [ "x86_64-linux" "aarch64-linux" "aarch64-darwin" ];
      forAll = f: nixpkgs.lib.genAttrs systems (system: f system nixpkgs.legacyPackages.${system});
    in {
      devShells = forAll (system: pkgs:
        let wamrc = gm_wasm.packages.${system}.wamrc or null;
        in {
          default = pkgs.mkShell ({
            packages = [
              # Unwrapped: the cc-wrapper injects host flags that break --target=wasm32.
              pkgs.llvmPackages.clang-unwrapped
              pkgs.llvmPackages.lld
              pkgs.wasm-tools
              pkgs.nodejs
              pkgs.git
              pkgs.curl
            ] ++ nixpkgs.lib.optional (wamrc != null) wamrc;
          } // nixpkgs.lib.optionalAttrs (wamrc != null) {
            # scripts/build.sh also writes dist/crypto.aot when WAMRC is set.
            WAMRC = "${wamrc}/bin/wamrc";
          });
        });
    };
}
