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
      proton = pkgs.callPackage ./packaging/nix/proton.nix { };
      putgd = pkgs.callPackage ./packaging/nix/package.nix {
        inherit sdk proton;
        source = self;
      };
    in {
      nixosModules = {
        appimage = ./tools/lab/nixos66/target/appimage.nix;
        appimage-run = ./packaging/nix/appimage-run.nix;
        hyprland-autostart = ./tools/lab/nixos66/target/autostart.nix;
      };
      packages.${system} = {
        inherit putgd;
        default = putgd;
        aws-sdk = sdk;
        proton-runtime = proton;
      };
      checks.${system}.putgd =
        let
          configFor = modules: (nixpkgs.lib.nixosSystem { inherit system modules; }).config;
          nixLd = configFor [
            self.nixosModules.appimage
            self.nixosModules.hyprland-autostart
            { programs.putgd.hyprlandAutostart.enable = true; }
          ];
          runner = configFor [ self.nixosModules.appimage-run ];
        in
        assert nixLd.programs.nix-ld.enable;
        assert builtins.elem "xdg-desktop-autostart.target" nixLd.systemd.user.targets.hyprland-autostart.wants;
        assert runner.programs.appimage.binfmt;
        putgd;
    };
}
