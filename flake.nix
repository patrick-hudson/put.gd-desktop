{
  description = "put.gd desktop capture and sharing";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-26.11";
  nixConfig = {
    extra-substituters = [ "https://patrick-hudson.cachix.org" ];
    extra-trusted-public-keys = [ "patrick-hudson.cachix.org-1:sYwpWtPkGVY3vJcsb3dX4DceqZpOHaLHhATrfcZAASE=" ];
  };

  outputs = { self, nixpkgs }:
    let
      system = "x86_64-linux";
      pkgs = nixpkgs.legacyPackages.${system};
      sdk = pkgs.callPackage ./packaging/nix/sdk.nix { };
      putgd = pkgs.callPackage ./packaging/nix/package.nix {
        inherit sdk;
        source = self;
      };
    in {
      nixosModules = {
        appimage = ./packaging/nix/appimage.nix;
        appimage-run = ./packaging/nix/appimage-run.nix;
        hyprland-autostart = ./tools/lab/nixos66/target/autostart.nix;
      };
      packages.${system} = {
        inherit putgd;
        default = putgd;
        aws-sdk = sdk;
      };
      checks.${system}.putgd = putgd;
    };
}
