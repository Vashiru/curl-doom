#!/usr/bin/env bash
# Build the machine's curl: upstream curl 8.18.0 (the version the distro
# ships, and the one every probe, test and simulator rule was written
# against), linked statically, with every protocol except file:// and every
# external library left out. The result is build/curl/curl. The system's
# /usr/bin/curl is not touched.
#
# Why: one machine step is one curl process. The distro curl loads 33 shared
# libraries and initialises OpenSSL on every start, which is most of the
# 13.4 ms a step costs. See docs/measurements.md ("The machine's curl").
#
# The source tarball is checked against Daniel Stenberg's release signature
# (key 27EDEAF22F3ABCEB50DB9A125CC908FDB71E12C2) and a pinned SHA-256.
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."

VER=8.18.0
SHA=40df79166e74aa20149365e11ee4c798a46ad57c34e4f68fd13100e2c9a91946
KEY=27EDEAF22F3ABCEB50DB9A125CC908FDB71E12C2
SRC=third_party/curlsrc
OUT=build/curl

mkdir -p "$SRC"
tarball="$SRC/curl-$VER.tar.xz"
[[ -f $tarball ]] || curl -sSfL -o "$tarball" "https://curl.se/download/curl-$VER.tar.xz"
[[ -f $tarball.asc ]] || curl -sSfL -o "$tarball.asc" "https://curl.se/download/curl-$VER.tar.xz.asc"
[[ -f $SRC/stenberg.asc ]] || curl -sSfL -o "$SRC/stenberg.asc" https://daniel.haxx.se/mykey.asc

echo "$SHA  $tarball" | sha256sum -c --quiet -
gnupg=$(mktemp -d)
trap 'rm -rf "$gnupg"' EXIT
GNUPGHOME=$gnupg gpg -q --import "$SRC/stenberg.asc" 2>/dev/null
GNUPGHOME=$gnupg gpg --status-fd 1 --verify "$tarball.asc" "$tarball" 2>/dev/null \
  | grep -q "^\[GNUPG:\] VALIDSIG $KEY " || { echo "build-curl: bad signature on $tarball" >&2; exit 1; }

tree="$OUT/curl-$VER"
rm -rf "$tree"
mkdir -p "$OUT"
tar -C "$OUT" -xf "$tarball"

cd "$tree"
./configure -q \
  --disable-shared --enable-static \
  --disable-http --disable-ftp --disable-ipfs --disable-ldap --disable-ldaps \
  --disable-rtsp --disable-proxy --disable-dict --disable-telnet --disable-tftp \
  --disable-pop3 --disable-imap --disable-smb --disable-smtp --disable-gopher \
  --disable-mqtt --disable-websockets \
  --disable-manual --disable-docs --disable-libcurl-option \
  --disable-ipv6 --disable-unix-sockets --disable-threaded-resolver \
  --disable-cookies --disable-http-auth --disable-doh --disable-mime \
  --disable-netrc --disable-alt-svc --disable-hsts --disable-ntlm \
  --without-ssl --without-zlib --without-brotli --without-zstd \
  --without-libpsl --without-libidn2 --without-nghttp2 --without-libssh2 \
  --without-libssh --without-librtmp --without-ngtcp2 --without-nghttp3 \
  --without-ca-bundle --without-ca-path \
  CFLAGS="-O2 -fno-pie" LDFLAGS="-static -no-pie"
# libtool drops a plain -static when linking the program; -all-static is its
# spelling for a fully static executable (configure's own link tests cannot
# take it, so it is given to make only).
make -s -j"$(nproc)" LDFLAGS="-all-static -no-pie" >/dev/null
cd - >/dev/null

cp "$tree/src/curl" "$OUT/curl"
strip "$OUT/curl"
if ! file "$OUT/curl" | grep -q 'statically linked'; then
  echo "build-curl: $OUT/curl is not statically linked" >&2; exit 1
fi
"$OUT/curl" --version | head -1
sha256sum "$OUT/curl" | cut -c1-64 > "$OUT/curl.sha256"
echo "build-curl: $OUT/curl sha256 $(cat "$OUT/curl.sha256")"
