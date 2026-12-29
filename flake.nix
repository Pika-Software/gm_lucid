{
  description = "The native module of Dreamwork for Garry's Mod";
  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";

  outputs =
    { nixpkgs, ... }:
    let
      system = "x86_64-linux";
      pkgs = nixpkgs.legacyPackages.${system};
    in
    {
      devShells.${system} = {
        default = pkgs.mkShell {
          packages = with pkgs; [ cmake ninja patchelf clang-tools ];
          # the game brings its own libraries, no paths of the Nix store in the module
          NIX_DONT_SET_RPATH = "1";
        };

        # Windows code checked from Linux: cmake --preset mingw64
        windows = pkgs.pkgsCross.mingwW64.mkShell {
          nativeBuildInputs = with pkgs; [ cmake ninja ];
        };
      };
    };
}
