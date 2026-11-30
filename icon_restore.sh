#!/bin/sh
# Run by the system's package service when this package is removed, and also when another version replaces it.
# With an icon theme applied, removing the last program that can change it puts the user's own icons back.
packages="/boot/system/packages /boot/home/config/packages"
installed() {
	for folder in $packages; do
		for file in "$folder"/$1-[0-9]*.hpkg; do
			[ -e "$file" ] && return 0
		done
	done
	return 1
}
# an update: another version of this package is already there
installed hdesktop && exit 0
# snaketracker, if it stays and has the icon themes, can still change them
for there in /boot/system/apps/SnakeTracker/SnakeTrackerIconRestore /boot/home/config/apps/SnakeTracker/SnakeTrackerIconRestore; do
	[ -x "$there" ] && installed snaketracker && exit 0
done
"$(dirname "$0")/../../data/hdesktop/hDesktopIconRestore"
# (never a reason to report the removal as failed)
exit 0
