#!/usr/bin/env bash
# Inside a disposable Arch container, as an unprivileged build user.
# The workflow supplies ccache as the compiler launcher, for the SDK and the app:
# Arch rolls, so an exact SDK prefix cache would rarely hit.
set -euo pipefail
jobs=$(nproc)
if [ -n "${RELEASE_TAG:-}" ]; then env -u PUTGD_GDRIVE_OAUTH_CLIENT_ID -u PUTGD_GDRIVE_OAUTH_CLIENT_SECRET -u PUTGD_DROPBOX_APP_KEY python tools/releases/verify_tag.py --tag "$RELEASE_TAG"; fi
ccache --zero-stats
env -u PUTGD_GDRIVE_OAUTH_CLIENT_ID -u PUTGD_GDRIVE_OAUTH_CLIENT_SECRET -u PUTGD_DROPBOX_APP_KEY bash tools/ci/sdk-source.sh
env -u PUTGD_GDRIVE_OAUTH_CLIENT_ID -u PUTGD_GDRIVE_OAUTH_CLIENT_SECRET -u PUTGD_DROPBOX_APP_KEY PUTGD_SDK_JOBS="$jobs" bash tools/releases/provision-sdk.sh
env -u PUTGD_GDRIVE_OAUTH_CLIENT_ID -u PUTGD_GDRIVE_OAUTH_CLIENT_SECRET -u PUTGD_DROPBOX_APP_KEY python tools/proton/provision_runtime.py
cmake --preset release -DPUTGD_OCR=ON -DBUILD_TESTING=OFF -DPUTGD_RELEASE_TAG="${RELEASE_TAG:-}" \
  -DPUTGD_BUNDLE_PROTON=ON -DCMAKE_INSTALL_PREFIX=/usr -DCMAKE_INSTALL_LIBDIR=lib \
  -DPUTGD_PACKAGE_TARGET=archlinux -DPUTGD_NAUTILUS_PLUGIN=ON \
  -DPUTGD_CAJA_PLUGIN=ON -DPUTGD_PEONY_PLUGIN=OFF -DPUTGD_KIO_PLUGIN=ON
unset PUTGD_GDRIVE_OAUTH_CLIENT_ID PUTGD_GDRIVE_OAUTH_CLIENT_SECRET PUTGD_DROPBOX_APP_KEY
cmake --build --preset release --parallel "$jobs"
ccache --show-stats
python tools/releases/arch.py
python tools/releases/debug_symbols.py stage --build build/release --installed build/release-packages/extracted --label archlinux --output build/debug-symbols
