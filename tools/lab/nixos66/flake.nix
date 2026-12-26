{
  description = "put.gd NixOS builder: unattended installer ISO";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-26.11";

  outputs = { self, nixpkgs, ... }:
  let
    # build.sh sees only this flake and a read-only mount of the product modules.
    putgdModules = if builtins.pathExists ./putgd-modules then ./putgd-modules else ../../../packaging/nix;
  in {
    nixosConfigurations.iso = nixpkgs.lib.nixosSystem {
      system = "x86_64-linux";
      specialArgs = { inherit nixpkgs putgdModules; };
      modules = [
        "${nixpkgs}/nixos/modules/installer/cd-dvd/installation-cd-minimal.nix"
        ./iso.nix
      ];
    };
    packages.x86_64-linux.iso = self.nixosConfigurations.iso.config.system.build.isoImage;

    # Evaluation check of the installed system with a stand-in disk layout.
    nixosConfigurations.target-check = nixpkgs.lib.nixosSystem {
      system = "x86_64-linux";
      specialArgs = { inherit putgdModules; };
      modules = [
        ./target/configuration.nix
        {
          fileSystems."/" = { device = "/dev/disk/by-label/PUTGD_ROOT"; fsType = "ext4"; };
          fileSystems."/boot" = { device = "/dev/disk/by-label/PUTGD_BOOT"; fsType = "vfat"; };
          boot.loader.systemd-boot.enable = true;
        }
      ];
    };
  };
}
