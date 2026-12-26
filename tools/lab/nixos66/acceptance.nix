# Build a temporary boot generation with the installed machine's hardware,
# boot loader and pinned desktop packages. Keep /etc/nixos unchanged.
{ desktop, route }:
assert builtins.elem desktop [ "hyprland" "plasma" ];
assert builtins.elem route [ "flake" "nix-ld" "appimage-run" ];
let
  machine = (builtins.getFlake "path:/etc/nixos").nixosConfigurations.nixos66;
  variant = machine.extendModules {
    specialArgs.putgdAcceptance = true;
    modules = [
      ({ lib, ... }: {
        imports = lib.optional (route == "nix-ld") ../../../packaging/nix/appimage.nix
          ++ lib.optional (route == "appimage-run") ../../../packaging/nix/appimage-run.nix;
        services.displayManager.defaultSession = lib.mkForce desktop;
      })
    ];
  };
in variant.config.system.build.toplevel
