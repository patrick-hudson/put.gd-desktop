{
  description = "put.gd desktop capture and sharing";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-26.11";
  nixConfig = {
    extra-substituters = [ "https://putgd.cachix.org" ];
    extra-trusted-public-keys = [ "putgd.cachix.org-1:+oejJEmBvrMmbYFKuDmumlKjeWm3P3+AWiiFTr7Y0oI=" ];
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
        appimage = ./packaging/nix/appimage.nix;
        appimage-run = ./packaging/nix/appimage-run.nix;
        hyprland-autostart = ./packaging/nix/autostart.nix;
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
