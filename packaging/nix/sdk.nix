{ stdenv, lib, fetchgit, fetchurl, gitMinimal, runCommand, cmake, ninja, pkg-config, curl, openssl, zlib }:

let
  sdk = (builtins.fromJSON (builtins.readFile ../../cmake/dependency-lock.json)).awsSdk;
  # Fetch the locked CRT trees directly so a shallow submodule fetch never
  # falls back to cloning the full history of AWS-LC or s2n.
  hashes = {
    aws-crt-cpp = "sha256-BKDhtjqpMFn/P5nOAqxQtjAzmRgrzk+k0Fn5l/hbFw4=";
    aws-c-auth = "sha256-0rBdMh0YwniXYO8tckmuK+QGtMxhAy/fNaFNs4ldGtw=";
    aws-c-cal = "sha256-KyZltR0t6UlCESgusIwJREkLnDRQYi0tSAyifNDoEQw=";
    aws-c-common = "sha256-huyEQmu2t8M3GerYtUZYuNO57+ylLobdaXyOpYHCeUI=";
    aws-c-compression = "sha256-r5Nbvd0iVmVWed/q4uMHL100h1WgTeLAN8FPilfJhMo=";
    aws-c-event-stream = "sha256-UbQS3xQEsgRas3IVbNc8fNdeDX5t5hCt/aWfU17aCBA=";
    aws-c-http = "sha256-zgAvGt8hsfw4FHRS/i69/MVvzYJqdMhcjgXL8PLyv8Y=";
    aws-c-io = "sha256-t6NrR+/cWZ6SvkuLO1o6HhAmsobTccdUgUU6vd/qFPs=";
    aws-c-mqtt = "sha256-WBB2nPfk2uC6z0lfsCHiqN9M3Djbkj75Fqe6z6vnwL0=";
    aws-c-s3 = "sha256-TvckDU0d95ZdU5xhjQMxfz9gO5yHFLO7JUKX6LOSKNE=";
    aws-c-sdkutils = "sha256-OhcXRnErqSB/Pg8XvYUfeDqCJXC/YtO2YFO5gYlNgdk=";
    aws-checksums = "sha256-KRU0SM7HWLuv9ssL6RLSVTxZ6v/yM4aKKdbsuF9x+VQ=";
    aws-lc = "sha256-HeVJrZrHCdCKfiasWqd9yQ1VgRxcXFS07D5EKwDpjmg=";
    s2n = "sha256-HbbVXL7siCjd1CLl3vllftsF2eoC8lbvEbnNsUmbu2s=";
    aws-verification-model-for-libcrypto = "sha256-MurG9DnDdFi1s5BifjjxzCGPgNEJ20x1wjlHYkBa6EE=";
  };
  archive = pin:
    let
      name = baseNameOf pin.path;
      repo = { aws-lc = "aws/aws-lc"; s2n = "aws/s2n-tls"; }.${name} or "awslabs/${name}";
    in fetchurl {
      name = "${name}.tar.gz";
      url = "https://codeload.github.com/${repo}/tar.gz/${pin.commit}";
      hash = hashes.${name};
    };
  # Match tools/ci/sdk-source.sh. Use the lock for the CRT sources too.
  base = fetchgit {
    url = sdk.repository;
    rev = sdk.commit;
    fetchSubmodules = false;
    nonConeMode = true;
    sparseCheckout = [
      "/*" "!/generated/*" "/generated/src/" "!/generated/src/*"
      "/generated/src/aws-cpp-sdk-s3/" "!/tools/code-generation/"
    ];
    hash = "sha256-2Gwq+mMYaJEwck0r+n+aDfOPIWUCmUHSRBDRg0BkniI=";
  };

in
stdenv.mkDerivation {
  pname = "putgd-aws-sdk";
  version = sdk.release;

  src = runCommand "aws-sdk-cpp-${sdk.release}-source" { nativeBuildInputs = [ gitMinimal ]; } (''
    cp -r --no-preserve=mode "${base}" "$out"
  '' + lib.concatMapStringsSep "\n" (pin: ''
    test "$(gzip -dc ${archive pin} | git get-tar-commit-id)" = ${lib.escapeShellArg pin.commit}
    mkdir -p "$out"/${lib.escapeShellArg pin.path}
    tar -xzf ${archive pin} --strip-components=1 -C "$out"/${lib.escapeShellArg pin.path}
  '') sdk.submodules);

  nativeBuildInputs = [ cmake ninja pkg-config ];
  buildInputs = [ curl openssl zlib ];
  buildPhase = ''
    runHook preBuild
    nice -n 10 cmake --build . --parallel "$NIX_BUILD_CORES"
    runHook postBuild
  '';

  cmakeFlags = [
    "-GNinja"
    "-DCMAKE_INSTALL_LIBDIR=lib"
    "-DBUILD_ONLY=s3"
    "-DBUILD_SHARED_LIBS=ON"
    "-DENABLE_TESTING=OFF"
    # No .git in the sandbox. Check the tarball commit IDs above instead.
    "-DENFORCE_SUBMODULE_VERSIONS=OFF"
    "-DAUTORUN_UNIT_TESTS=OFF"
    "-DENABLE_UNITY_BUILD=ON"
    "-DUSE_OPENSSL=ON"
  ];
}
