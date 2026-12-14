// What hdesktop and its tray helper (the item it puts in the Deskbar's tray) have in common.
#ifndef HDESKTOP_TRAY_HELPER_H
#define HDESKTOP_TRAY_HELPER_H

#define HDESKTOP_TRAY_HELPER_NAME "hDesktopTrayHelper"
#define HDESKTOP_TRAY_HELPER_SIGNATURE "application/x-vnd.hdesktop-trayhelper"

// Raised whenever the helper or its messages change: hdesktop then takes an older helper out of the Deskbar and puts
// its own one in.
#ifdef HD_VITRUVIAN
static const int32 kTrayHelperVersion = 5;
// Vitruvian never frees the sender's copy of a message over 40 KB to another program, and the pictures are more than
// that once a second. So there they stay out of the reply: one area of the helper's holds them, one after another in the
// order of the items ("pixels", then "small"), and the reply says "area" (int32) and each picture's size in bytes
// ("pixels size" and "small size", int32). hdesktop copies them into the reply it received before reading it.
#else
static const int32 kTrayHelperVersion = 4;
#endif

// The request: "name" (string, once for each tray item wanted), "scale" (float) and, while the pointer rests on an item,
// "tip" (string, its name) to have its tool tip's text too.
static const uint32 kTrayHelperCapture = 'hTCp';
// Wheel turns for one item: "name" (string) and "notches" (int32, positive away from the user). The helper hands them to the
// item's view itself, with its tool tip put aside meanwhile: the item then changes as it does in the Deskbar, but does not
// pop that tool tip up (hdesktop shows its own).
static const uint32 kTrayHelperWheel = 'hTCw';
// The reply: "version" (int32), and for each item that could be drawn "name" (string), "width" and "height" (int32),
// "back" (int32: its background colors as 0x00RRGGBB, three of them) and "pixels" (B_RAW_TYPE, B_RGBA32 rows), drawn at
// the requested scale, and "swidth", "sheight" and "small" (the same picture at the item's own size). "tip" (string) is the
// text of the tool tip that was asked for, when the item has one made of text.
static const uint32 kTrayHelperPictures = 'hTCr';

#endif
