#!/bin/sh
# Makes the downloads for Linux: an AppImage, and an archive with the same files. Runs in a
# container of Debian 12, because a program only starts on systems whose C library is at least as
# new as the one it was built with:
#
#   docker run --rm -v "$PWD:/source:ro" -v "$PWD/build/packages:/packages" \
#     -v /usr/share/wayland-protocols:/usr/share/wayland-protocols:ro \
#     debian:12 /source/packaging/linux.sh
#
# The descriptions of the Wayland extensions come from outside, because those of Debian 12 are too
# old. They are only text, so that does not change where the program runs.
set -eu

# What mounts an AppImage when it is opened. To take a newer one, change both.
runtime_url=https://github.com/AppImage/type2-runtime/releases/download/20251108/runtime-x86_64
runtime_sha256=2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d

apt-get update -q
DEBIAN_FRONTEND=noninteractive apt-get install -yq --no-install-recommends \
  ca-certificates cmake curl gcc libc6-dev libcurl4-openssl-dev libegl-dev libfontconfig-dev \
  libwayland-dev libx11-dev libxi-dev libxkbcommon-dev make nasm pkg-config squashfs-tools
if ! [ -e /usr/share/pkgconfig/wayland-protocols.pc ]; then
  mkdir -p /usr/share/pkgconfig
  printf '%s\n' 'pkgdatadir=/usr/share/wayland-protocols' 'Name: Wayland Protocols' \
    'Description: Wayland protocol files' 'Version: 0' > /usr/share/pkgconfig/wayland-protocols.pc
fi

cmake -S /source -B /build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr
cmake --build /build --parallel "${JOBS:-$(nproc)}" --target manga-reader app_test
ctest --test-dir /build --output-on-failure -R '^app$'

# The licenses ask to come along with the program.
{
  echo "Manga Reader"
  echo
  cat /source/LICENSE
  echo
  echo "It contains the following. This software is based in part on the work of the"
  echo "Independent JPEG Group. SQLite is in the public domain."
  for file in /source/third_party/*/LICENSE* /source/third_party/*/COPYING; do
    printf '\n\n======== %s ========\n\n' "$(basename "$(dirname "$file")")"
    cat "$file"
  done
} > /packages/licenses.txt

app=/tmp/app
DESTDIR=$app cmake --install /build --strip
install -Dm644 /packages/licenses.txt $app/usr/share/licenses/manga-reader/licenses.txt
name=manga-reader-linux-x86_64
tar -C $app -czf /packages/$name.tar.gz --owner=0 --group=0 --transform "s,^usr,$name," usr

# An AppImage is the runtime followed by a file system, which has these at its top.
ln -s usr/bin/manga-reader $app/AppRun
ln -s usr/share/applications/manga-reader.desktop $app/manga-reader.desktop
ln -s usr/share/icons/hicolor/scalable/apps/manga-reader.svg $app/manga-reader.svg
ln -s manga-reader.svg $app/.DirIcon
curl -fsSL --retry 3 -o /tmp/runtime $runtime_url
echo "$runtime_sha256  /tmp/runtime" | sha256sum -c
mksquashfs $app /tmp/files -root-owned -noappend -comp zstd -quiet -no-progress
cat /tmp/runtime /tmp/files > /packages/$name.AppImage
chmod +x /packages/$name.AppImage
