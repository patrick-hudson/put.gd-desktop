{ lib, stdenv, cacert, fetchNpmDeps, gitMinimal, nodejs, python3, proot, runCommand }:

let
  src = ../../tools/proton;
  lock = builtins.fromJSON (builtins.readFile (src + "/runtime-lock.json"));
  # The provisioner verifies the commit IDs and clean Git work trees. Keep
  # the shallow commit, trees and selected blobs, without timestamps, remotes
  # or an index from the build machine. A full WebPackages clone is enormous.
  checkout = name: url: rev: dirs: hash: runCommand "${name}-${builtins.substring 0 12 rev}.pack" {
    nativeBuildInputs = [ gitMinimal cacert ];
    outputHash = hash;
    outputHashAlgo = "sha256";
    GIT_HTTP_LOW_SPEED_LIMIT = 1;
    GIT_HTTP_LOW_SPEED_TIME = 60;
  } ''
    git init -q
    git remote add origin ${lib.escapeShellArg url}
    git sparse-checkout set --cone ${dirs}
    git fetch --no-tags --depth=1 --filter=blob:none origin ${rev}
    git checkout -q --detach ${rev}
    git cat-file --batch-all-objects --batch-check='%(objectname)' |
      LC_ALL=C sort | git pack-objects --threads=1 --window=0 --no-reuse-object --stdout > "$out"
  '';
  sdkDirs = "cli incubating/account/js config/js";
  cryptoDirs = "packages/crypto";
  sdk = checkout "sdk" lock.sourceUrl lock.sourceReference sdkDirs
    "sha256-3kNXwVSrlrtEzuvgzrWlwmSCLWWy0jILQNRSDfyhU+8=";
  crypto = checkout "crypto" lock.cryptoSourceUrl lock.cryptoSourceReference cryptoDirs
    "sha256-4yr4oPfSoeLBhgvs/kxXBp5G7KFILTpfOPweMDUkE+4=";
  npm = fetchNpmDeps {
    inherit src;
    hash = "sha256-0yWm8x+zROnjZpyXp4zeKFvI5BlLtsNnO5R/Cpkut9g=";
  };
in
runCommand "putgd-proton-${lock.sdkVersion}" {
  nativeBuildInputs = [ gitMinimal nodejs python3 proot ];
  passthru = { inherit sdk crypto npm; };
} ''
  export HOME=$TMPDIR/home
  mkdir "$HOME"
  restore() (
    git init -q "$1"
    cd "$1"
    git unpack-objects -q < "$2"
    echo "$3" > .git/shallow
    shift 3
    git sparse-checkout set --cone "$@"
    git checkout -q --detach "$(cat .git/shallow)"
  )
  restore sdk ${sdk} ${lock.sourceReference} ${sdkDirs}
  restore crypto ${crypto} ${lock.cryptoSourceReference} ${cryptoDirs}
  cp -r --no-preserve=mode ${npm} cache
  export npm_config_cache=$PWD/cache npm_config_offline=true
  # The compiler and the helper both request the FHS glibc loader. Give
  # only this sandboxed build the loader path without rewriting either ELF.
  proot -b ${stdenv.cc.libc}/lib:/lib64 python3 ${src}/provision_runtime.py \
    --offline --source "$PWD/sdk" --crypto-source "$PWD/crypto" --output "$PWD/result"
  cd result
  mkdir "$out"
  cp -r putgd-proton-runtime manifest.json THIRD-PARTY-NOTICES.txt redistribution "$out/"
  echo "$(python3 -c 'import json; print(json.load(open("redistribution/SOURCES.json"))["helperSha256"])')  putgd-proton-runtime" | sha256sum -c -
''
