#!/bin/sh
# Builds hdesktop-vitruvian_<version>_amd64.deb from out-vitruvian (run make -f Makefile.vitruvian first).
set -e
cd "$(dirname "$0")"
ver=$(tr -d 'v \r\n' < VERSION)-40
vos=$(dpkg-query -W -f='${Version}' vos)
root=$(mktemp -d)
trap 'rm -rf "$root"' EXIT
chmod 755 "$root"
mkdir -p "$root/DEBIAN" "$root/system/apps"
install -m 755 out-vitruvian/hdesktop "$root/system/apps/hdesktop"
# the item hDesktop puts in the Deskbar's tray, to mirror the other items and the Deskbar's clock
mkdir -p "$root/system/data/hdesktop"
install -m 755 out-vitruvian/hDesktopTrayHelper "$root/system/data/hdesktop/hDesktopTrayHelper"
# what "Get Themes" runs
install -m 755 out-vitruvian/hDesktopUpdateHelper "$root/system/data/hdesktop/hDesktopUpdateHelper"
cat > "$root/DEBIAN/postinst" <<'END'
#!/bin/sh
# a .deb carries no file attributes, and icons and signatures are looked up in them: copied from the resources
resattr -O -o /system/apps/hdesktop /system/apps/hdesktop || true
resattr -O -o /system/data/hdesktop/hDesktopTrayHelper /system/data/hdesktop/hDesktopTrayHelper || true
resattr -O -o /system/data/hdesktop/hDesktopUpdateHelper /system/data/hdesktop/hDesktopUpdateHelper || true
END
chmod 755 "$root/DEBIAN/postinst"
# the entry in the Deskbar's Applications menu
mkdir -p "$root/system/data/deskbar/menu/Applications"
ln -s /system/apps/hdesktop "$root/system/data/deskbar/menu/Applications/hDesktop"
cat > "$root/DEBIAN/control" <<EOC
Package: hdesktop-vitruvian
Version: $ver
Architecture: amd64
Maintainer: ablyssx74 <noreply@users.noreply.github.com>
Depends: vos (>= 0.7.0+git250), vos (<< 0.8~), vos-abi-2, libsdl2-2.0-0, libgl1, libgl1-mesa-dri, libglu1-mesa, libcurl4t64, wireplumber, pkexec
Section: x11
Priority: optional
Description: hDesktop, the dock, for Vitruvian
 The Haiku hDesktop: a zooming dock with the running programs, the system tray and an application menu.
 Start it from /system/apps; "Start Automatically" in its preferences adds it to your UserBootscript.
EOC
dpkg-deb --root-owner-group --build "$root" "hdesktop-vitruvian_${ver}_amd64.deb"
