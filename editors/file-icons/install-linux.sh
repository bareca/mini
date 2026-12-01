#!/bin/sh
# Gives .mini files the Mini icon in your Linux file manager (Nemo, Nautilus, Thunar, Dolphin, ...).
# Per-user install: no sudo needed.
#
#   ./install-linux.sh              install
#   ./install-linux.sh --uninstall  remove
set -e

HERE=$(cd "$(dirname "$0")" && pwd)
ASSETS="$HERE/../../assets"
DATA="${XDG_DATA_HOME:-$HOME/.local/share}"
ICONS="$DATA/icons/hicolor"
MIME="$DATA/mime"
SIZES="16 22 24 32 48 64 128 256"

refresh() {
    update-mime-database "$MIME" >/dev/null 2>&1 || echo "note: update-mime-database not found (install shared-mime-info)"
    gtk-update-icon-cache -f -t "$ICONS" >/dev/null 2>&1 || true
}

if [ "$1" = "--uninstall" ]; then
    rm -f "$ICONS/scalable/mimetypes/text-x-mini.svg" "$MIME/packages/text-x-mini.xml"
    for s in $SIZES; do rm -f "$ICONS/${s}x${s}/mimetypes/text-x-mini.png"; done
    refresh
    echo "Removed the Mini file icon."
    exit 0
fi

if [ ! -f "$ASSETS/mini-file.svg" ]; then
    echo "error: cannot find $ASSETS/mini-file.svg (run this script from inside the mini repository)" >&2
    exit 1
fi

mkdir -p "$ICONS/scalable/mimetypes" "$MIME/packages"
cp "$ASSETS/mini-file.svg" "$ICONS/scalable/mimetypes/text-x-mini.svg"
for s in $SIZES; do
    mkdir -p "$ICONS/${s}x${s}/mimetypes"
    cp "$ASSETS/png/mini-file-$s.png" "$ICONS/${s}x${s}/mimetypes/text-x-mini.png"
done

cat > "$MIME/packages/text-x-mini.xml" <<'XML'
<?xml version="1.0" encoding="UTF-8"?>
<mime-info xmlns="http://www.freedesktop.org/standards/shared-mime-info">
  <mime-type type="text/x-mini">
    <comment>Mini source file</comment>
    <sub-class-of type="text/plain"/>
    <glob pattern="*.mini"/>
    <icon name="text-x-mini"/>
    <generic-icon name="text-x-mini"/>
  </mime-type>
</mime-info>
XML

refresh
echo "Installed the Mini file icon for *.mini files."
echo "If the icon does not show up yet, restart the file manager:  nemo -q   (Linux Mint)   or   nautilus -q"
