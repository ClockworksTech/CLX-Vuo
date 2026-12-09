#!/bin/sh
# Builds clockworks.clx.vuonode. VUO_SDK points at the SDK's framework folder
# (default: where the Vuo SDK installer puts it). INSTALL=1 copies the node
# set into the User Modules folder.
set -eu
cd "$(dirname "$0")"
sdk="${VUO_SDK:-/Library/Developer/Vuo/framework}"
compile="$sdk/vuo-compile"
out=build
set_dir="$out/clockworks.clx"
rm -rf "$out"
mkdir -p "$set_dir/examples" "$set_dir/descriptions"

archs=""
for arch in arm64 x86_64; do
    [ -e "$sdk/Vuo.framework/Modules/OBJC-$arch.h.pch" ] && archs="$archs $arch"
done

build() {
    src="$1" ext="$2"
    name="$(basename "$src" .c)"
    parts=""
    for arch in $archs; do
        "$compile" "src/$src" -I src -I src/compat --target "$arch-apple-macosx10.13.0" --output "$out/$name-$arch.$ext"
        parts="$parts $out/$name-$arch.$ext"
    done
    lipo -create $parts -output "$set_dir/$name.$ext"
}

build ClxReceiver.c bc
for node in src/clockworks.clx.*.c; do
    build "$(basename "$node")" vuonode
done
cp examples/*.vuo "$set_dir/examples/" 2>/dev/null || true
cp descriptions/*.md "$set_dir/descriptions/"
(cd "$set_dir" && rm -f ../clockworks.clx.vuonode && zip -qr ../clockworks.clx.vuonode .)
echo "Built $out/clockworks.clx.vuonode ($archs )"

if [ "${INSTALL:-0}" = 1 ]; then
    modules="$HOME/Library/Application Support/Vuo/Modules"
    mkdir -p "$modules"
    cp "$out/clockworks.clx.vuonode" "$modules/"
    echo "Installed to $modules"
fi
