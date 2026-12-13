#!/usr/bin/env bash
# make_release.sh VERSION - TCashMiner release archives in release/ :
#   TCashMiner-V-windows.zip      dist/windows (exe + tg_kernels.bin) + pkg/windows + docs
#   TCashMiner-V-linux.tar.gz     dist/linux217 (glibc 2.17 binary) + tg_kernels.bin + pkg/linux + docs
#   tcashminer-V.tar.gz           HiveOS custom miner (folder tcashminer/) : binary + kernels + pkg/hiveos + docs
#   TCashMiner-V-source.tar.gz    source tree (same files as the git repository)
#   SHA256SUMS.txt
# With BUNDLE=path, also writes a git bundle (branch main, one commit by gacanga) of the source tree.
set -euo pipefail
V="${1:?usage: make_release.sh VERSION}"
cd "$(dirname "$0")/.."
ROOT=$PWD
OUT=$ROOT/release
STAGE=$(mktemp -d)
trap 'rm -rf "$STAGE"' EXIT
mkdir -p "$OUT"
DOCS="README.md README.fr.md LICENSE NOTICE THIRD_PARTY_NOTICES.md CHANGELOG.md"
for f in dist/windows/tcashminer.exe dist/windows/tg_kernels.bin dist/linux217/tcashminer dist/tg_kernels.bin $DOCS; do
  [[ -f $f ]] || { echo "missing $f"; exit 1; }
done
cmp -s dist/windows/tg_kernels.bin dist/tg_kernels.bin || { echo "dist/windows/tg_kernels.bin differs from dist/tg_kernels.bin"; exit 1; }

# --- Windows
W=$STAGE/TCashMiner-$V-windows
mkdir -p "$W"
cp dist/windows/tcashminer.exe dist/tg_kernels.bin pkg/windows/* $DOCS "$W/"
rm -f "$OUT/TCashMiner-$V-windows.zip"
(cd "$STAGE" && zip -qr -X "$OUT/TCashMiner-$V-windows.zip" "TCashMiner-$V-windows")

# --- Linux
L=$STAGE/TCashMiner-$V-linux
mkdir -p "$L"
cp dist/linux217/tcashminer dist/tg_kernels.bin pkg/linux/* $DOCS "$L/"
chmod 755 "$L/tcashminer" "$L"/*.sh
chmod 644 "$L/tg_kernels.bin" "$L"/*.conf "$L"/*.md "$L/LICENSE" "$L/NOTICE"
tar --owner=0 --group=0 --numeric-owner -C "$STAGE" -czf "$OUT/TCashMiner-$V-linux.tar.gz" "TCashMiner-$V-linux"

# --- HiveOS
H=$STAGE/hive/tcashminer
mkdir -p "$H"
cp dist/linux217/tcashminer dist/tg_kernels.bin pkg/hiveos/* $DOCS "$H/"
sed -i "s/^CUSTOM_VERSION=.*/CUSTOM_VERSION=$V/" "$H/h-manifest.conf"
sed -i "s/\"ver\":\"[0-9.]*\"/\"ver\":\"$V\"/; s/ver: \"[0-9.]*\"/ver: \"$V\"/" "$H/h-stats.sh"
chmod 755 "$H/tcashminer" "$H"/*.sh
chmod 644 "$H/tg_kernels.bin" "$H/h-manifest.conf" "$H"/*.md "$H/LICENSE" "$H/NOTICE"
tar --owner=0 --group=0 --numeric-owner -C "$STAGE/hive" -czf "$OUT/tcashminer-$V.tar.gz" tcashminer

# --- source
S=$STAGE/src/TCashMiner-$V
mkdir -p "$S"
SRC_LIST="src gpu/tg_engine.cpp gpu/tg_api.h gpu/tg_kernels.cu gpu/cuda_djezo gpu/blake3 gpu/cpu_tromp gpu/LICENSE_MIT
          tools/pack_kernels.py tools/build_linux.sh tools/make_release.sh tests pkg windows/build_v2.sh
          build_v2.bat build_kernels.bat BUILD.md .gitignore $DOCS"
for p in $SRC_LIST; do
  mkdir -p "$S/$(dirname "$p")"
  cp -r "$p" "$S/$p"
done
find "$S" -name '*.sh' -exec chmod 755 {} +
tar --owner=0 --group=0 --numeric-owner -C "$STAGE/src" -czf "$OUT/TCashMiner-$V-source.tar.gz" "TCashMiner-$V"

if [[ -n ${BUNDLE:-} ]]; then
  G=$STAGE/git
  cp -r "$S" "$G"
  (cd "$G" && git init -q -b main && git add -A \
     && git -c user.name=gacanga -c user.email=gacanga@users.noreply.github.com -c core.autocrlf=false \
            commit -q -m "TCashMiner $V - GPU miner for TCASH (TCSH), Equihash 200,9 BLAKE3, pool and solo, no dev fee" \
     && git bundle create "$BUNDLE" main && git log --oneline -1)
fi

cd "$OUT"
sha256sum "TCashMiner-$V-windows.zip" "TCashMiner-$V-linux.tar.gz" "tcashminer-$V.tar.gz" "TCashMiner-$V-source.tar.gz" > "SHA256SUMS-TCashMiner-$V.txt"
cat "SHA256SUMS-TCashMiner-$V.txt"
ls -la "TCashMiner-$V-windows.zip" "TCashMiner-$V-linux.tar.gz" "tcashminer-$V.tar.gz" "TCashMiner-$V-source.tar.gz"
