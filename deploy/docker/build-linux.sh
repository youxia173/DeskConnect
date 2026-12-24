#!/usr/bin/env bash
set -euo pipefail
export QT_QPA_PLATFORM=offscreen
export LANG=C.UTF-8
# The bind-mounted checkout belongs to the runner user, not container root.
git config --global --add safe.directory "$PWD"
cmake -P cmake/tests/GitVersionTests.cmake
cmake -S . -B build-release-linux -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX=/usr -DCMAKE_PREFIX_PATH="${QTDIR:-/opt/qt}" \
  -DSKIP_BUILD_TESTS=ON -DENABLE_BLUETOOTH=ON
cmake --build build-release-linux --parallel 4
ctest --test-dir build-release-linux/src/unittests --output-on-failure -R '^BluetoothTests$'
mkdir -p dist
export QTDIR=/opt/qt
export BUILD_BIN="$PWD/build-release-linux/bin"
bash deploy/linux/make-portable.sh
# The Bluetooth bridge lives in the GUI, not deskconnect-core. Do not publish
# a release that silently omits its Qt runtime dependency.
test -f "$PWD/dist/DeskConnect/lib/libQt6Bluetooth.so.6"
test -x "$PWD/dist/DeskConnect/bin/deskconnect-rtc"
payload="$PWD/dist/DeskConnect"
# Exercise the shipped plugin tree in isolation. Running the regular build-tree
# tests alone would silently find the SDK's TLS backend even if packaging missed it.
test -s "$payload/plugins/tls/libqopensslbackend.so"
(
  check="$(mktemp -d)"
  trap 'rm -rf "$check"' EXIT
  cp build-release-linux/src/unittests/gui/core/ScreenShareTests "$check/"
  printf '[Paths]\nPrefix = %s\nPlugins = plugins\n' "$payload" > "$check/qt.conf"
  LD_LIBRARY_PATH="$payload/lib:$QTDIR/lib" QT_PLUGIN_PATH="$payload/plugins" \
    QT_QPA_PLATFORM_PLUGIN_PATH="$payload/plugins/platforms" \
    "$check/ScreenShareTests" screenTlsBackend
)
linked="$(LD_LIBRARY_PATH="$payload/lib" ldd "$payload/bin/deskflow")"
for lib in libavcodec libavutil libswscale; do
  if [[ "$linked" != *"=> $payload/lib/$lib.so."* ]]; then
    echo "Packaged GUI did not load bundled $lib" >&2
    echo "$linked" >&2
    exit 1
  fi
done
# Keep the published Linux packages runnable on Ubuntu 24.04.
test -e "$payload/lib/libQt6Core.so.6.8.3"
test -e "$payload/lib/libicui18n.so.73"
if echo "$linked" | grep -Eq 'libicu(i18n|uc|data)\.so\.(7[5-9]|[8-9][0-9])|GLIBC_2\.4[0-9]'; then
  echo "Packaged GUI depends on a newer ICU or glibc than Ubuntu 24.04" >&2
  echo "$linked" >&2
  exit 1
fi
if objdump -T "$payload/lib/libQt6Gui.so.6" | grep -q 'GLIBC_2\.4[0-9]'; then
  echo "Bundled Qt requires a newer glibc than Ubuntu 24.04" >&2
  exit 1
fi
SKIP_PORTABLE_REFRESH=1 bash deploy/linux/make-deb.sh
bash deploy/linux/make-appimage.sh
