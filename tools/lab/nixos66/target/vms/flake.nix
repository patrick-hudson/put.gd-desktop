{
  description = "put.gd NixOS lab guests, one per desktop";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-26.11";

  # nix build .#vm-<desktop>     runnable VM sharing the host store: ./result/bin/run-nixos-<desktop>-vm
  # nix build .#image-<desktop>  standalone UEFI qcow2 golden for tools/lab
  outputs = { nixpkgs, ... }:
    let
      lib = nixpkgs.lib;
      desktops = [ "gnome" "plasma" "hyprland" "cinnamon" "budgie" "xfce" ];
      mk = de: lib.nixosSystem {
        system = "x86_64-linux";
        modules = [ ./guest.nix ./desktops/${de}.nix { networking.hostName = "nixos-${de}"; } ];
      };
      systems = lib.genAttrs desktops mk;
    in {
      nixosConfigurations = systems;
      packages.x86_64-linux =
        lib.mapAttrs' (de: s: lib.nameValuePair "vm-${de}" s.config.system.build.vm) systems
        // lib.mapAttrs' (de: s: lib.nameValuePair "image-${de}" s.config.system.build.images.qemu-efi) systems;
    };
}
