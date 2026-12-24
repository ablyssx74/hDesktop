// The "QNX" theme: in place of the dock, the desktop of QNX Neutrino 6 (Photon): a shelf down the right edge of the
// screen, with the programs in groups that open and close and its panels at the bottom (System Monitor, CD Player, World
// View), and a taskbar along the bottom edge with the Launch button, a button for every program, the tray and the clock.
//
// This file is part of hdesktop.cpp (included there, once): it uses what that has for the dock (the docked apps, the
// tray pictures and their clicks, the settings).
#ifndef HDESKTOP_QNX_THEME_H
#define HDESKTOP_QNX_THEME_H

// Hidden, the Deskbar still leaves a window one pixel in size in its corner, a white dot: while it is to be hidden that goes
// off the screen. (It comes back to the corner by itself if the Deskbar shows itself, and is put off the screen again.)
static void QnxKeepDeskbarOutOfSight() {
#ifdef SHELL_HOST_HIDES_DESKBAR
    return;      // (the host hides its own Deskbar window: nothing moves it back)
#endif
    BMessenger bar("application/x-vnd.Be-TSKB");
    // (its window's own frame: BDeskbar::Frame() tells where its bar is, not how small the window has become)
    BMessage ask(B_GET_PROPERTY), answer;
    ask.AddSpecifier("Frame");
    ask.AddSpecifier("Window", "Deskbar");
    BRect frame;
    if (bar.SendMessage(&ask, &answer, 200000, 200000) != B_OK || answer.FindRect("result", &frame) != B_OK
        || frame.Width() > 2.0f || frame.Height() > 2.0f || frame.right < 0.0f) return;
    BMessage move(B_SET_PROPERTY);
    move.AddSpecifier("Frame");
    move.AddSpecifier("Window", "Deskbar");
    move.AddRect("data", BRect(-20.0f, -20.0f, -19.0f, -19.0f));
    bar.SendMessage(&move);
}

// The Launch button's picture, hDesktop's own drawing (HVIF): a ship's compass, a bolder rose at small sizes.
static const uint8 kQnxLaunchIcon[] = {
    0x6e, 0x63, 0x69, 0x66, 0x16, 0x01, 0x00, 0x00, 0x00, 0x46, 0x03, 0x1c, 0x22, 0x30, 0x03, 0xbe, 0x96, 0x3e, 0x03, 0xfa,
    0xde, 0x8c, 0x03, 0x16, 0x30, 0x5c, 0x03, 0x30, 0x60, 0x9c, 0x03, 0x56, 0x8c, 0xc6, 0x03, 0x40, 0x74, 0xb0, 0x03, 0x46,
    0x30, 0x06, 0x03, 0xe2, 0xb4, 0x34, 0x03, 0xa6, 0x78, 0x14, 0x03, 0xff, 0xe0, 0x60, 0x03, 0xd2, 0x96, 0x18, 0x03, 0xec,
    0xbe, 0x34, 0x03, 0xff, 0xf4, 0xb4, 0x03, 0x28, 0x56, 0x94, 0x03, 0x5c, 0x92, 0xce, 0x03, 0xff, 0xce, 0x3a, 0x03, 0xde,
    0xa0, 0x1a, 0x03, 0xff, 0xec, 0x78, 0x03, 0xf4, 0xb8, 0x20, 0x03, 0xff, 0xf0, 0xaa, 0x38, 0x0a, 0x28, 0x60, 0x42, 0xcc,
    0x4d, 0xc2, 0x70, 0xcb, 0xe7, 0xc4, 0x55, 0xcb, 0x34, 0xc6, 0x06, 0xca, 0x36, 0x54, 0x57, 0xc9, 0x1d, 0xc7, 0x85, 0xca,
    0x68, 0xc5, 0xd4, 0xcb, 0x68, 0x4b, 0x5f, 0xc2, 0x3e, 0x60, 0xc0, 0x59, 0xcc, 0xb3, 0xbe, 0x74, 0x60, 0x38, 0x5f, 0xba,
    0xde, 0xcb, 0x68, 0xb9, 0x2d, 0xca, 0x68, 0x2c, 0xc9, 0x1d, 0xb6, 0x7c, 0x54, 0xb5, 0x7e, 0xc6, 0x06, 0xb4, 0xcb, 0xc4,
    0x55, 0xb4, 0x65, 0xc2, 0x70, 0x23, 0x42, 0xb4, 0x65, 0xbe, 0xa8, 0xb4, 0xcb, 0xbc, 0xc3, 0xb5, 0x7e, 0xbb, 0x12, 0xb6,
    0x7c, 0x30, 0x2c, 0xb7, 0xfb, 0xb9, 0x2d, 0xb6, 0xb0, 0xba, 0xde, 0xb5, 0xb0, 0x38, 0x25, 0xbe, 0x74, 0x24, 0xc0, 0x59,
    0xb4, 0x65, 0xc2, 0x3e, 0x24, 0x4b, 0x25, 0xc5, 0xd4, 0xb5, 0xb0, 0xc7, 0x85, 0xb6, 0xb0, 0x57, 0xb7, 0xfb, 0xca, 0x36,
    0x30, 0xcb, 0x34, 0xbb, 0x12, 0xcb, 0xe7, 0xbc, 0xc3, 0xcc, 0x4d, 0xbe, 0xa8, 0x0a, 0x28, 0xcb, 0xe7, 0x40, 0x5e, 0xc1,
    0xa4, 0x5d, 0xc3, 0x89, 0xca, 0x9c, 0xc5, 0x3a, 0xc9, 0x9c, 0x52, 0xc8, 0x51, 0xc8, 0x51, 0x52, 0xc9, 0x9c, 0xc5, 0x3a,
    0xca, 0x9c, 0xc3, 0x89, 0x5d, 0xc1, 0xa4, 0x5e, 0x40, 0xcb, 0xe7, 0xbd, 0xdc, 0x5e, 0xbb, 0xf7, 0x5d, 0xba, 0x46, 0xca,
    0x9c, 0x2e, 0xc9, 0x9c, 0xb7, 0x2f, 0xc8, 0x51, 0xb5, 0xe4, 0x52, 0xb4, 0xe4, 0xc5, 0x3a, 0x23, 0xc3, 0x89, 0x22, 0xc1,
    0xa4, 0xb3, 0x99, 0x40, 0x22, 0xbd, 0xdc, 0x23, 0xbb, 0xf7, 0xb4, 0xe4, 0xba, 0x46, 0xb5, 0xe4, 0x2e, 0xb7, 0x2f, 0xb7,
    0x2f, 0x2e, 0xb5, 0xe4, 0xba, 0x46, 0xb4, 0xe4, 0xbb, 0xf7, 0x23, 0xbd, 0xdc, 0x22, 0x40, 0xb3, 0x99, 0xc1, 0xa4, 0x22,
    0xc3, 0x89, 0x23, 0xc5, 0x3a, 0xb4, 0xe4, 0x52, 0xb5, 0xe4, 0xc8, 0x51, 0xb7, 0x2f, 0xc9, 0x9c, 0x2e, 0xca, 0x9c, 0xba,
    0x46, 0x5d, 0xbb, 0xf7, 0x5e, 0xbd, 0xdc, 0x0a, 0x28, 0xcb, 0x1b, 0x40, 0xcb, 0x02, 0xc1, 0x8b, 0x5b, 0xc3, 0x3c, 0xc9,
    0xe9, 0x4d, 0x57, 0xc6, 0x6c, 0xc7, 0xd2, 0xc7, 0xd2, 0xc6, 0x6c, 0x57, 0x4d, 0xc9, 0xe9, 0xc3, 0x3c, 0x5b, 0xc1, 0x8b,
    0xcb, 0x02, 0x40, 0xcb, 0x1b, 0xbd, 0xf5, 0xcb, 0x02, 0xbc, 0x44, 0x5b, 0x33, 0xc9, 0xe9, 0xb9, 0x14, 0x57, 0xb7, 0xae,
    0xc7, 0xd2, 0x29, 0xc6, 0x6c, 0xb5, 0x97, 0x4d, 0x25, 0xc3, 0x3c, 0xb4, 0x7e, 0xc1, 0x8b, 0xb4, 0x65, 0x40, 0xb4, 0x7e,
    0xbd, 0xf5, 0x25, 0xbc, 0x44, 0xb5, 0x97, 0x33, 0x29, 0xb9, 0x14, 0xb7, 0xae, 0xb7, 0xae, 0xb9, 0x14, 0x29, 0x33, 0xb5,
    0x97, 0xbc, 0x44, 0x25, 0xbd, 0xf5, 0xb4, 0x7e, 0x40, 0xb4, 0x65, 0xc1, 0x8b, 0xb4, 0x7e, 0xc3, 0x3c, 0x25, 0x4d, 0xb5,
    0x97, 0xc6, 0x6c, 0x29, 0xc7, 0xd2, 0xb7, 0xae, 0x57, 0xb9, 0x14, 0xc9, 0xe9, 0x33, 0x5b, 0xbc, 0x44, 0xcb, 0x02, 0xbd,
    0xf5, 0x0a, 0x22, 0x24, 0x45, 0xb4, 0x65, 0xc0, 0x40, 0xb4, 0x65, 0xbe, 0xc1, 0xb4, 0xb2, 0xbd, 0x42, 0xb5, 0x18, 0xbb,
    0xde, 0xb5, 0xb0, 0xba, 0x78, 0xb6, 0x7c, 0xb9, 0x46, 0x2b, 0xb8, 0x14, 0xb8, 0x7a, 0xb7, 0x16, 0xb9, 0xac, 0x28, 0x34,
    0xb5, 0x7e, 0xbc, 0x5d, 0xb4, 0xe4, 0x3b, 0x24, 0xbf, 0x40, 0xb4, 0x65, 0xc0, 0xbf, 0xb4, 0x65, 0xc2, 0x3e, 0xb4, 0xb2,
    0xc3, 0xa2, 0xb5, 0x18, 0xc3, 0x3c, 0x28, 0xc1, 0xf1, 0x27, 0xc0, 0xa6, 0xb5, 0x97, 0x3f, 0xb5, 0x97, 0xbd, 0xf5, 0x27,
    0xbc, 0xaa, 0xb6, 0x16, 0xbb, 0x78, 0x29, 0xba, 0x46, 0xb7, 0x2f, 0xb9, 0x2d, 0xb7, 0xfb, 0xb8, 0x48, 0xb8, 0xe0, 0x2b,
    0xb9, 0xe0, 0xb6, 0xc9, 0xbb, 0x12, 0x28, 0xbc, 0x44, 0x27, 0xbd, 0x8f, 0xb5, 0x97, 0xbe, 0xda, 0xb5, 0x97, 0x41, 0x27,
    0xc1, 0x8b, 0x0a, 0x28, 0xc9, 0xe9, 0x40, 0xc9, 0xd0, 0x44, 0xc9, 0x6a, 0x48, 0xc8, 0xd0, 0xc4, 0x55, 0xc8, 0x04, 0x4f,
    0x52, 0x52, 0x4f, 0xc8, 0x04, 0xc4, 0x55, 0xc8, 0xd0, 0x48, 0xc9, 0x6a, 0x44, 0xc9, 0xd0, 0x40, 0xc9, 0xe9, 0x3c, 0xc9,
    0xd0, 0x38, 0xc9, 0x6a, 0xbb, 0x2b, 0xc8, 0xd0, 0x31, 0xc8, 0x04, 0x2e, 0x52, 0xb7, 0x7c, 0x4f, 0xb6, 0xb0, 0xc4, 0x55,
    0xb6, 0x16, 0x48, 0xb5, 0xb0, 0x44, 0xb5, 0x97, 0x40, 0xb5, 0xb0, 0x3c, 0xb6, 0x16, 0x38, 0xb6, 0xb0, 0xbb, 0x2b, 0xb7,
    0x7c, 0x31, 0x2e, 0x2e, 0x31, 0xb7, 0x7c, 0xbb, 0x2b, 0xb6, 0xb0, 0x38, 0xb6, 0x16, 0x3c, 0xb5, 0xb0, 0x40, 0xb5, 0x97,
    0x44, 0xb5, 0xb0, 0x48, 0xb6, 0x16, 0xc4, 0x55, 0xb6, 0xb0, 0x4f, 0xb7, 0x7c, 0x52, 0x2e, 0xc8, 0x04, 0x31, 0xc8, 0xd0,
    0xbb, 0x2b, 0xc9, 0x6a, 0x38, 0xc9, 0xd0, 0x3c, 0x0a, 0x28, 0xc9, 0x1d, 0x40, 0xc9, 0x04, 0xc1, 0x3e, 0xc8, 0x9e, 0xc2,
    0xa4, 0x55, 0xc4, 0x08, 0x53, 0xc5, 0x3a, 0xc6, 0x53, 0xc6, 0x53, 0xc5, 0x3a, 0x53, 0xc4, 0x08, 0x55, 0xc2, 0xa4, 0xc8,
    0x9e, 0xc1, 0x3e, 0xc9, 0x04, 0x40, 0xc9, 0x1d, 0xbe, 0x42, 0xc9, 0x04, 0xbc, 0xdc, 0xc8, 0x9e, 0xbb, 0x78, 0x55, 0xba,
    0x46, 0x53, 0xb9, 0x2d, 0xc6, 0x53, 0x2d, 0xc5, 0x3a, 0x2b, 0xc4, 0x08, 0xb6, 0xe2, 0xc2, 0xa4, 0xb6, 0x7c, 0xc1, 0x3e,
    0xb6, 0x63, 0x40, 0xb6, 0x7c, 0xbe, 0x42, 0xb6, 0xe2, 0xbc, 0xdc, 0x2b, 0xbb, 0x78, 0x2d, 0xba, 0x46, 0xb9, 0x2d, 0xb9,
    0x2d, 0xba, 0x46, 0x2d, 0xbb, 0x78, 0x2b, 0xbc, 0xdc, 0xb6, 0xe2, 0xbe, 0x42, 0xb6, 0x7c, 0x40, 0xb6, 0x63, 0xc1, 0x3e,
    0xb6, 0x7c, 0xc2, 0xa4, 0xb6, 0xe2, 0xc4, 0x08, 0x2b, 0xc5, 0x3a, 0x2d, 0xc6, 0x53, 0xb9, 0x2d, 0x53, 0xba, 0x46, 0x55,
    0xbb, 0x78, 0xc8, 0x9e, 0xbc, 0xdc, 0xc9, 0x04, 0xbe, 0x42, 0x0a, 0x28, 0xc4, 0x55, 0xbe, 0x5b, 0xc4, 0x3c, 0xbf, 0x40,
    0xc4, 0x08, 0xc0, 0x40, 0xc3, 0xa2, 0xc1, 0x0c, 0xc3, 0x3c, 0xc1, 0xd8, 0x47, 0x47, 0xc1, 0xd8, 0xc3, 0x3c, 0xc1, 0x0c,
    0xc3, 0xa2, 0xc0, 0x40, 0xc4, 0x08, 0xbf, 0x40, 0xc4, 0x3c, 0xbe, 0x5b, 0xc4, 0x55, 0xbd, 0x76, 0xc4, 0x3c, 0xbc, 0x76,
    0xc4, 0x08, 0xbb, 0xaa, 0xc3, 0xa2, 0xba, 0xde, 0xc3, 0x3c, 0x32, 0x47, 0xb9, 0x7a, 0xc1, 0xd8, 0xb9, 0x14, 0xc1, 0x0c,
    0xb8, 0xae, 0xc0, 0x40, 0xb8, 0x7a, 0xbf, 0x40, 0xb8, 0x61, 0xbe, 0x5b, 0xb8, 0x7a, 0xbd, 0x76, 0xb8, 0xae, 0xbc, 0x76,
    0xb9, 0x14, 0xbb, 0xaa, 0xb9, 0x7a, 0xba, 0xde, 0x32, 0x32, 0xba, 0xde, 0xb9, 0x7a, 0xbb, 0xaa, 0xb9, 0x14, 0xbc, 0x76,
    0xb8, 0xae, 0xbd, 0x76, 0xb8, 0x7a, 0xbe, 0x5b, 0xb8, 0x61, 0xbf, 0x40, 0xb8, 0x7a, 0xc0, 0x40, 0xb8, 0xae, 0xc1, 0x0c,
    0xb9, 0x14, 0xc1, 0xd8, 0xb9, 0x7a, 0x47, 0x32, 0xc3, 0x3c, 0xba, 0xde, 0xc3, 0xa2, 0xbb, 0xaa, 0xc4, 0x08, 0xbc, 0x76,
    0xc4, 0x3c, 0xbd, 0x76, 0x0a, 0x28, 0x49, 0x3e, 0xc3, 0x3c, 0xbf, 0xa6, 0xc3, 0x23, 0xc0, 0x59, 0xc2, 0xd6, 0x43, 0x47,
    0xc1, 0x8b, 0xc2, 0x0a, 0xc2, 0x0a, 0xc1, 0x8b, 0x47, 0x43, 0xc2, 0xd6, 0xc0, 0x59, 0xc3, 0x23, 0xbf, 0xa6, 0xc3, 0x3c,
    0x3e, 0x49, 0xbe, 0x42, 0xc3, 0x3c, 0xbd, 0x8f, 0xc3, 0x23, 0x39, 0xc2, 0xd6, 0xbc, 0x5d, 0x47, 0xbb, 0xde, 0xc2, 0x0a,
    0x35, 0xc1, 0x8b, 0xbb, 0x12, 0x43, 0xba, 0xc5, 0xc0, 0x59, 0xba, 0xac, 0xbf, 0xa6, 0x33, 0x3e, 0xba, 0xac, 0xbe, 0x42,
    0xba, 0xc5, 0xbd, 0x8f, 0xbb, 0x12, 0x39, 0x35, 0xbc, 0x5d, 0xbb, 0xde, 0xbb, 0xde, 0xbc, 0x5d, 0x35, 0x39, 0xbb, 0x12,
    0xbd, 0x8f, 0xba, 0xc5, 0xbe, 0x42, 0xba, 0xac, 0x3e, 0x33, 0xbf, 0xa6, 0xba, 0xac, 0xc0, 0x59, 0xba, 0xc5, 0x43, 0xbb,
    0x12, 0xc1, 0x8b, 0x35, 0xc2, 0x0a, 0xbb, 0xde, 0x47, 0xbc, 0x5d, 0xc2, 0xd6, 0x39, 0xc3, 0x23, 0xbd, 0x8f, 0xc3, 0x3c,
    0xbe, 0x42, 0x0a, 0x04, 0xc5, 0x08, 0xba, 0x78, 0xc3, 0x0a, 0x40, 0x40, 0x40, 0x40, 0xbc, 0x76, 0x0a, 0x03, 0x4c, 0x34,
    0x40, 0x40, 0x40, 0x39, 0x0a, 0x03, 0x4c, 0x34, 0x47, 0x40, 0x40, 0x40, 0x0a, 0x04, 0xc5, 0x08, 0xc5, 0x08, 0x40, 0xc3,
    0x0a, 0x40, 0x40, 0xc3, 0x0a, 0x40, 0x0a, 0x03, 0x4c, 0x4c, 0x40, 0x40, 0x47, 0x40, 0x0a, 0x03, 0x4c, 0x4c, 0x40, 0x47,
    0x40, 0x40, 0x0a, 0x04, 0xba, 0x78, 0xc5, 0x08, 0xbc, 0x76, 0x40, 0x40, 0x40, 0x40, 0xc3, 0x0a, 0x0a, 0x03, 0x34, 0x4c,
    0x40, 0x40, 0x40, 0x47, 0x0a, 0x03, 0x34, 0x4c, 0x39, 0x40, 0x40, 0x40, 0x0a, 0x04, 0xba, 0x78, 0xba, 0x78, 0x40, 0xbc,
    0x76, 0x40, 0x40, 0xbc, 0x76, 0x40, 0x0a, 0x03, 0x34, 0x34, 0x40, 0x40, 0x39, 0x40, 0x0a, 0x03, 0x34, 0x34, 0x40, 0x39,
    0x40, 0x40, 0x0a, 0x04, 0x40, 0x26, 0xc2, 0x57, 0xbd, 0x29, 0x40, 0x40, 0xbd, 0x29, 0xbd, 0x29, 0x0a, 0x03, 0x40, 0xb5,
    0xfd, 0x40, 0x40, 0xbd, 0x76, 0xbd, 0x76, 0x0a, 0x03, 0x40, 0xb5, 0xfd, 0xc2, 0x0a, 0xbd, 0x76, 0x40, 0x40, 0x0a, 0x04,
    0x5a, 0x40, 0xc2, 0x57, 0xc2, 0x57, 0x40, 0x40, 0xc2, 0x57, 0xbd, 0x29, 0x0a, 0x03, 0xc9, 0x83, 0x40, 0x40, 0x40, 0xc2,
    0x0a, 0xbd, 0x76, 0x0a, 0x03, 0xc9, 0x83, 0x40, 0xc2, 0x0a, 0xc2, 0x0a, 0x40, 0x40, 0x0a, 0x04, 0x40, 0x5a, 0xbd, 0x29,
    0xc2, 0x57, 0x40, 0x40, 0xc2, 0x57, 0xc2, 0x57, 0x0a, 0x03, 0x40, 0xc9, 0x83, 0x40, 0x40, 0xc2, 0x0a, 0xc2, 0x0a, 0x0a,
    0x03, 0x40, 0xc9, 0x83, 0xbd, 0x76, 0xc2, 0x0a, 0x40, 0x40, 0x0a, 0x04, 0x26, 0x40, 0xbd, 0x29, 0xbd, 0x29, 0x40, 0x40,
    0xbd, 0x29, 0xc2, 0x57, 0x0a, 0x03, 0xb5, 0xfd, 0x40, 0x40, 0x40, 0xbd, 0x76, 0xc2, 0x0a, 0x0a, 0x03, 0xb5, 0xfd, 0x40,
    0xbd, 0x76, 0xbd, 0x76, 0x40, 0x40, 0x0a, 0x18, 0xc1, 0xd8, 0x40, 0x45, 0xc0, 0x40, 0xc1, 0x8b, 0xc0, 0xbf, 0xc1, 0x3e,
    0xc1, 0x3e, 0xc0, 0xbf, 0xc1, 0x8b, 0xc0, 0x40, 0x45, 0x40, 0xc1, 0xd8, 0xbf, 0x40, 0x45, 0xbe, 0xc1, 0xc1, 0x8b, 0xbe,
    0x42, 0xc1, 0x3e, 0xbd, 0xf5, 0xc0, 0xbf, 0x3b, 0xc0, 0x40, 0xbd, 0xa8, 0x40, 0x3b, 0xbf, 0x40, 0xbd, 0xf5, 0xbe, 0xc1,
    0xbe, 0x42, 0xbe, 0x42, 0xbe, 0xc1, 0xbd, 0xf5, 0xbf, 0x40, 0x3b, 0x40, 0xbd, 0xa8, 0xc0, 0x40, 0x3b, 0xc0, 0xbf, 0xbd,
    0xf5, 0xc1, 0x3e, 0xbe, 0x42, 0xc1, 0x8b, 0xbe, 0xc1, 0x45, 0xbf, 0x40, 0x0a, 0x18, 0x44, 0x40, 0xc1, 0x3e, 0x41, 0xc1,
    0x25, 0x42, 0xc0, 0xd8, 0xc0, 0xd8, 0x42, 0xc1, 0x25, 0x41, 0xc1, 0x3e, 0x40, 0x44, 0x3f, 0xc1, 0x3e, 0x3e, 0xc1, 0x25,
    0xbe, 0xa8, 0xc0, 0xd8, 0xbe, 0x5b, 0x42, 0xbe, 0x42, 0x41, 0x3c, 0x40, 0xbe, 0x42, 0x3f, 0xbe, 0x5b, 0x3e, 0xbe, 0xa8,
    0xbe, 0xa8, 0x3e, 0xbe, 0x5b, 0x3f, 0xbe, 0x42, 0x40, 0x3c, 0x41, 0xbe, 0x42, 0x42, 0xbe, 0x5b, 0xc0, 0xd8, 0xbe, 0xa8,
    0xc1, 0x25, 0x3e, 0xc1, 0x3e, 0x3f, 0x0a, 0x0c, 0xbf, 0xf3, 0xbf, 0x40, 0xbf, 0xda, 0xbf, 0x8d, 0xbf, 0x8d, 0xbf, 0xda,
    0xbf, 0x40, 0xbf, 0xf3, 0x3e, 0xbf, 0xda, 0xbe, 0xc1, 0xbf, 0x8d, 0xbe, 0xa8, 0xbf, 0x40, 0xbe, 0xc1, 0x3e, 0x3e, 0xbe,
    0xc1, 0xbf, 0x40, 0xbe, 0xa8, 0xbf, 0x8d, 0xbe, 0xc1, 0xbf, 0xda, 0x3e, 0x0a, 0x28, 0x5f, 0x40, 0xcb, 0xe7, 0xc1, 0xa4,
    0xcb, 0x81, 0xc3, 0x89, 0xca, 0xb5, 0x4e, 0x59, 0xc7, 0x06, 0x56, 0x56, 0xc7, 0x06, 0x59, 0x4e, 0xca, 0xb5, 0xc3, 0x89,
    0xcb, 0x81, 0xc1, 0xa4, 0xcb, 0xe7, 0x40, 0x5f, 0xbd, 0xdc, 0xcb, 0xe7, 0xbb, 0xf7, 0xcb, 0x81, 0x32, 0xca, 0xb5, 0xb8,
    0x7a, 0x59, 0x2a, 0x56, 0x27, 0xc7, 0x06, 0xb4, 0xcb, 0x4e, 0xb3, 0xff, 0xc3, 0x89, 0xb3, 0x99, 0xc1, 0xa4, 0x21, 0x40,
    0xb3, 0x99, 0xbd, 0xdc, 0xb3, 0xff, 0xbb, 0xf7, 0xb4, 0xcb, 0x32, 0x27, 0xb8, 0x7a, 0x2a, 0x2a, 0xb8, 0x7a, 0x27, 0x32,
    0xb4, 0xcb, 0xbb, 0xf7, 0xb3, 0xff, 0xbd, 0xdc, 0xb3, 0x99, 0x40, 0x21, 0xc1, 0xa4, 0xb3, 0x99, 0xc3, 0x89, 0xb3, 0xff,
    0x4e, 0xb4, 0xcb, 0xc7, 0x06, 0x27, 0x56, 0x2a, 0x59, 0xb8, 0x7a, 0xca, 0xb5, 0x32, 0xcb, 0x81, 0xbb, 0xf7, 0xcb, 0xe7,
    0xbd, 0xdc, 0x0a, 0x28, 0x5c, 0x40, 0xca, 0xce, 0xc1, 0x8b, 0xca, 0x68, 0xc3, 0x3c, 0x59, 0xc4, 0xd4, 0xc8, 0xd0, 0xc6,
    0x53, 0xc7, 0x9e, 0xc7, 0x9e, 0xc6, 0x53, 0xc8, 0xd0, 0xc4, 0xd4, 0x59, 0xc3, 0x3c, 0xca, 0x68, 0xc1, 0x8b, 0xca, 0xce,
    0x40, 0x5c, 0xbd, 0xf5, 0xca, 0xce, 0xbc, 0x44, 0xca, 0x68, 0xba, 0xac, 0x59, 0xb9, 0x2d, 0xc8, 0xd0, 0xb7, 0xe2, 0xc7,
    0x9e, 0xb6, 0xb0, 0xc6, 0x53, 0x27, 0xc4, 0xd4, 0xb5, 0x18, 0xc3, 0x3c, 0xb4, 0xb2, 0xc1, 0x8b, 0x24, 0x40, 0xb4, 0xb2,
    0xbd, 0xf5, 0xb5, 0x18, 0xbc, 0x44, 0x27, 0xba, 0xac, 0xb6, 0xb0, 0xb9, 0x2d, 0xb7, 0xe2, 0xb7, 0xe2, 0xb9, 0x2d, 0xb6,
    0xb0, 0xba, 0xac, 0x27, 0xbc, 0x44, 0xb5, 0x18, 0xbd, 0xf5, 0xb4, 0xb2, 0x40, 0x24, 0xc1, 0x8b, 0xb4, 0xb2, 0xc3, 0x3c,
    0xb5, 0x18, 0xc4, 0xd4, 0x27, 0xc6, 0x53, 0xb6, 0xb0, 0xc7, 0x9e, 0xb7, 0xe2, 0xc8, 0xd0, 0xb9, 0x2d, 0x59, 0xba, 0xac,
    0xca, 0x68, 0xbc, 0x44, 0xca, 0xce, 0xbd, 0xf5, 0x0a, 0x28, 0x4c, 0x3b, 0xc4, 0x6e, 0xbe, 0xda, 0xc4, 0x3c, 0xbf, 0xda,
    0xc3, 0xd6, 0xc0, 0xd8, 0xc3, 0x3c, 0x45, 0x47, 0x47, 0x45, 0xc3, 0x3c, 0xc0, 0xd8, 0xc3, 0xd6, 0xbf, 0xda, 0xc4, 0x3c,
    0xbe, 0xda, 0xc4, 0x6e, 0x3b, 0x4c, 0xbc, 0xaa, 0xc4, 0x6e, 0xbb, 0xaa, 0xc4, 0x3c, 0xba, 0xac, 0xc3, 0xd6, 0x31, 0xc3,
    0x3c, 0x2f, 0x47, 0xb8, 0x48, 0x45, 0xb7, 0xae, 0xc0, 0xd8, 0xb7, 0x48, 0xbf, 0xda, 0xb7, 0x16, 0xbe, 0xda, 0x2a, 0x3b,
    0xb7, 0x16, 0xbc, 0xaa, 0xb7, 0x48, 0xbb, 0xaa, 0xb7, 0xae, 0xba, 0xac, 0xb8, 0x48, 0x31, 0x2f, 0x2f, 0x31, 0xb8, 0x48,
    0xba, 0xac, 0xb7, 0xae, 0xbb, 0xaa, 0xb7, 0x48, 0xbc, 0xaa, 0xb7, 0x16, 0x3b, 0x2a, 0xbe, 0xda, 0xb7, 0x16, 0xbf, 0xda,
    0xb7, 0x48, 0xc0, 0xd8, 0xb7, 0xae, 0x45, 0xb8, 0x48, 0x47, 0x2f, 0xc3, 0x3c, 0x31, 0xc3, 0xd6, 0xba, 0xac, 0xc4, 0x3c,
    0xbb, 0xaa, 0xc4, 0x6e, 0xbc, 0xaa, 0x0a, 0x03, 0xc6, 0x3a, 0xb9, 0x46, 0x40, 0x40, 0x40, 0x34, 0x0a, 0x03, 0xc6, 0x3a,
    0xb9, 0x46, 0x4c, 0x40, 0x40, 0x40, 0x0a, 0x03, 0xc6, 0x3a, 0xc6, 0x3a, 0x40, 0x40, 0x4c, 0x40, 0x0a, 0x03, 0xc6, 0x3a,
    0xc6, 0x3a, 0x40, 0x4c, 0x40, 0x40, 0x0a, 0x03, 0xb9, 0x46, 0xc6, 0x3a, 0x40, 0x40, 0x40, 0x4c, 0x0a, 0x03, 0xb9, 0x46,
    0xc6, 0x3a, 0x34, 0x40, 0x40, 0x40, 0x0a, 0x03, 0xb9, 0x46, 0xb9, 0x46, 0x40, 0x40, 0x34, 0x40, 0x0a, 0x03, 0xb9, 0x46,
    0xb9, 0x46, 0x40, 0x34, 0x40, 0x40, 0x0a, 0x03, 0x40, 0x22, 0x40, 0x40, 0xbc, 0x10, 0xbc, 0x10, 0x0a, 0x03, 0x40, 0x22,
    0xc3, 0x70, 0xbc, 0x10, 0x40, 0x40, 0x0a, 0x03, 0x5e, 0x40, 0x40, 0x40, 0xc3, 0x70, 0xbc, 0x10, 0x0a, 0x03, 0x5e, 0x40,
    0xc3, 0x70, 0xc3, 0x70, 0x40, 0x40, 0x0a, 0x03, 0x40, 0x5e, 0x40, 0x40, 0xc3, 0x70, 0xc3, 0x70, 0x0a, 0x03, 0x40, 0x5e,
    0xbc, 0x10, 0xc3, 0x70, 0x40, 0x40, 0x0a, 0x03, 0x22, 0x40, 0x40, 0x40, 0xbc, 0x10, 0xc3, 0x70, 0x0a, 0x03, 0x22, 0x40,
    0xbc, 0x10, 0xbc, 0x10, 0x40, 0x40, 0x0a, 0x10, 0x46, 0x40, 0xc1, 0xf1, 0xc0, 0xa6, 0xc1, 0x72, 0xc1, 0x72, 0xc0, 0xa6,
    0xc1, 0xf1, 0x40, 0x46, 0xbe, 0xda, 0xc1, 0xf1, 0xbe, 0x0e, 0xc1, 0x72, 0xbd, 0x8f, 0xc0, 0xa6, 0x3a, 0x40, 0xbd, 0x8f,
    0xbe, 0xda, 0xbe, 0x0e, 0xbe, 0x0e, 0xbe, 0xda, 0xbd, 0x8f, 0x40, 0x3a, 0xc0, 0xa6, 0xbd, 0x8f, 0xc1, 0x72, 0xbe, 0x0e,
    0xc1, 0xf1, 0xbe, 0xda, 0x0a, 0x0c, 0xc1, 0x0c, 0x40, 0xc0, 0xd8, 0xc0, 0x59, 0xc0, 0x59, 0xc0, 0xd8, 0x40, 0xc1, 0x0c,
    0xbf, 0x27, 0xc0, 0xd8, 0xbe, 0xa8, 0xc0, 0x59, 0xbe, 0x74, 0x40, 0xbe, 0xa8, 0xbf, 0x27, 0xbf, 0x27, 0xbe, 0xa8, 0x40,
    0xbe, 0x74, 0xc0, 0x59, 0xbe, 0xa8, 0xc0, 0xd8, 0xbf, 0x27, 0x38, 0x0a, 0x00, 0x01, 0x00, 0x08, 0x1a, 0xff, 0x0a, 0x01,
    0x01, 0x01, 0x08, 0x1a, 0xff, 0x0a, 0x02, 0x01, 0x02, 0x08, 0x1a, 0xff, 0x0a, 0x03, 0x01, 0x03, 0x08, 0x1a, 0xff, 0x0a,
    0x04, 0x01, 0x04, 0x08, 0x1a, 0xff, 0x0a, 0x05, 0x01, 0x05, 0x08, 0x1a, 0xff, 0x0a, 0x06, 0x01, 0x06, 0x08, 0x1a, 0xff,
    0x0a, 0x07, 0x01, 0x07, 0x08, 0x1a, 0xff, 0x0a, 0x08, 0x01, 0x08, 0x08, 0x1a, 0xff, 0x0a, 0x09, 0x01, 0x09, 0x08, 0x1a,
    0xff, 0x0a, 0x0a, 0x01, 0x0a, 0x08, 0x1a, 0xff, 0x0a, 0x08, 0x01, 0x0b, 0x08, 0x1a, 0xff, 0x0a, 0x09, 0x01, 0x0c, 0x08,
    0x1a, 0xff, 0x0a, 0x0a, 0x01, 0x0d, 0x08, 0x1a, 0xff, 0x0a, 0x08, 0x01, 0x0e, 0x08, 0x1a, 0xff, 0x0a, 0x09, 0x01, 0x0f,
    0x08, 0x1a, 0xff, 0x0a, 0x0a, 0x01, 0x10, 0x08, 0x1a, 0xff, 0x0a, 0x08, 0x01, 0x11, 0x08, 0x1a, 0xff, 0x0a, 0x09, 0x01,
    0x12, 0x08, 0x1a, 0xff, 0x0a, 0x0a, 0x01, 0x13, 0x08, 0x1a, 0xff, 0x0a, 0x08, 0x01, 0x14, 0x08, 0x1a, 0xff, 0x0a, 0x0b,
    0x01, 0x15, 0x08, 0x1a, 0xff, 0x0a, 0x0c, 0x01, 0x16, 0x08, 0x1a, 0xff, 0x0a, 0x08, 0x01, 0x17, 0x08, 0x1a, 0xff, 0x0a,
    0x0b, 0x01, 0x18, 0x08, 0x1a, 0xff, 0x0a, 0x0c, 0x01, 0x19, 0x08, 0x1a, 0xff, 0x0a, 0x08, 0x01, 0x1a, 0x08, 0x1a, 0xff,
    0x0a, 0x0b, 0x01, 0x1b, 0x08, 0x1a, 0xff, 0x0a, 0x0c, 0x01, 0x1c, 0x08, 0x1a, 0xff, 0x0a, 0x08, 0x01, 0x1d, 0x08, 0x1a,
    0xff, 0x0a, 0x0b, 0x01, 0x1e, 0x08, 0x1a, 0xff, 0x0a, 0x0c, 0x01, 0x1f, 0x08, 0x1a, 0xff, 0x0a, 0x08, 0x01, 0x20, 0x08,
    0x1a, 0xff, 0x0a, 0x0d, 0x01, 0x21, 0x08, 0x1a, 0xff, 0x0a, 0x0e, 0x01, 0x22, 0x08, 0x1a, 0xff, 0x0a, 0x01, 0x01, 0x23,
    0x08, 0x00, 0x19, 0x0a, 0x0f, 0x01, 0x24, 0x08, 0x00, 0x19, 0x0a, 0x10, 0x01, 0x25, 0x08, 0x00, 0x19, 0x0a, 0x11, 0x01,
    0x26, 0x08, 0x00, 0x19, 0x0a, 0x12, 0x01, 0x27, 0x08, 0x00, 0x19, 0x0a, 0x11, 0x01, 0x28, 0x08, 0x00, 0x19, 0x0a, 0x12,
    0x01, 0x29, 0x08, 0x00, 0x19, 0x0a, 0x11, 0x01, 0x2a, 0x08, 0x00, 0x19, 0x0a, 0x12, 0x01, 0x2b, 0x08, 0x00, 0x19, 0x0a,
    0x11, 0x01, 0x2c, 0x08, 0x00, 0x19, 0x0a, 0x12, 0x01, 0x2d, 0x08, 0x00, 0x19, 0x0a, 0x13, 0x01, 0x2e, 0x08, 0x00, 0x19,
    0x0a, 0x14, 0x01, 0x2f, 0x08, 0x00, 0x19, 0x0a, 0x13, 0x01, 0x30, 0x08, 0x00, 0x19, 0x0a, 0x14, 0x01, 0x31, 0x08, 0x00,
    0x19, 0x0a, 0x13, 0x01, 0x32, 0x08, 0x00, 0x19, 0x0a, 0x14, 0x01, 0x33, 0x08, 0x00, 0x19, 0x0a, 0x13, 0x01, 0x34, 0x08,
    0x00, 0x19, 0x0a, 0x14, 0x01, 0x35, 0x08, 0x00, 0x19, 0x0a, 0x08, 0x01, 0x36, 0x08, 0x00, 0x19, 0x0a, 0x15, 0x01, 0x37,
    0x08, 0x00, 0x19,
};

namespace qnx {

static const float kShelfWidth = 150.0f;
static float kBarHeight = 28.0f;       // (the XP style's taskbar is higher: set when a theme starts)
static const float kRowHeight = 24.0f;
static const float kHeaderHeight = 19.0f;

// The theme's colours, the light ones as they are at the start (see SetPalette()).
static rgb_color kPanel, kPanelLight, kPanelDark, kEdge, kWell, kText, kHover, kMeter, kActive, kBlue, kCurrent, kMiniWindow,
    kCellRim, kSelect, kTrayGround, kTaskWell, kPressed;

// (set before the theme's windows are made)
static void SetPalette(bool dark, bool xp = false, bool eleven = false) {
    const struct { rgb_color* colour; rgb_color light, night; } palette[] = {
        { &kPanel, { 214, 214, 214, 255 }, { 52, 54, 58, 255 } },
        { &kPanelLight, { 244, 244, 244, 255 }, { 88, 91, 97, 255 } },
        { &kPanelDark, { 150, 150, 150, 255 }, { 24, 25, 28, 255 } },
        { &kEdge, { 70, 70, 70, 255 }, { 6, 6, 8, 255 } },
        { &kWell, { 190, 190, 190, 255 }, { 30, 31, 35, 255 } },
        { &kText, { 0, 0, 0, 255 }, { 224, 226, 230, 255 } },
        { &kHover, { 232, 232, 232, 255 }, { 68, 71, 78, 255 } },
        { &kMeter, { 175, 196, 175, 255 }, { 58, 112, 74, 255 } },
        { &kActive, { 255, 255, 255, 255 }, { 34, 36, 41, 255 } },
        { &kBlue, { 66, 108, 150, 255 }, { 30, 50, 74, 255 } },
        { &kCurrent, { 96, 140, 184, 255 }, { 54, 92, 134, 255 } },
        { &kMiniWindow, { 244, 244, 244, 255 }, { 142, 148, 158, 255 } },
        { &kCellRim, { 255, 255, 255, 255 }, { 150, 170, 196, 255 } },
        { &kSelect, { 168, 182, 204, 255 }, { 62, 84, 120, 255 } },
        // a program's button on the taskbar: set into the bar, and in color while its program is in front
        { &kTaskWell, { 228, 228, 228, 255 }, { 42, 44, 49, 255 } },
        { &kPressed, { 108, 124, 192, 255 }, { 62, 82, 138, 255 } },
        // (the tray items draw light text and dark pictures)
        { &kTrayGround, { 104, 118, 138, 255 }, { 78, 90, 108, 255 } },
    };
    for (const auto& entry : palette) *entry.colour = dark ? entry.night : entry.light;
    if (eleven) {      // the 11 style's menus (its taskbar draws itself)
        kPanel = dark ? rgb_color{ 38, 40, 47, 255 } : rgb_color{ 243, 246, 250, 255 };
        kPanelLight = dark ? rgb_color{ 60, 63, 74, 255 } : rgb_color{ 255, 255, 255, 255 };
        kPanelDark = dark ? rgb_color{ 24, 26, 31, 255 } : rgb_color{ 205, 210, 220, 255 };
        kEdge = dark ? rgb_color{ 74, 77, 88, 255 } : rgb_color{ 190, 196, 208, 255 };
        kText = dark ? rgb_color{ 238, 240, 244, 255 } : rgb_color{ 24, 26, 30, 255 };
        kSelect = dark ? rgb_color{ 62, 66, 80, 255 } : rgb_color{ 218, 228, 242, 255 };
        return;
    }
    if (!xp) return;
    // the XP style's menus (the taskbar draws itself)
    kPanel = dark ? rgb_color{ 36, 36, 38, 255 } : rgb_color{ 252, 252, 248, 255 };
    kPanelLight = dark ? rgb_color{ 70, 70, 74, 255 } : rgb_color{ 255, 255, 255, 255 };
    kPanelDark = dark ? rgb_color{ 18, 18, 20, 255 } : rgb_color{ 172, 168, 153, 255 };
    kEdge = dark ? rgb_color{ 88, 88, 92, 255 } : rgb_color{ 10, 80, 200, 255 };
    kText = dark ? rgb_color{ 232, 232, 232, 255 } : rgb_color{ 0, 0, 0, 255 };
    kSelect = dark ? rgb_color{ 54, 118, 52, 255 } : rgb_color{ 176, 204, 248, 255 };
}

// A view drawn whole into a picture of its own first and then put on the screen in one step, so that nothing flickers.
class BufferedView : public BView {
public:
    BufferedView(BRect frame, const char* name)
        : BView(frame, name, B_FOLLOW_ALL, B_WILL_DRAW | B_PULSE_NEEDED), fBuffer(nullptr), fCanvas(nullptr) {
        SetViewColor(B_TRANSPARENT_COLOR);
    }
    ~BufferedView() override { delete fBuffer; }

    void Draw(BRect) override { Redraw(); }

    // (the window locked)
    void Redraw() {
        const BRect bounds = Bounds();
        if (fBuffer == nullptr || fBuffer->Bounds() != bounds) {
            delete fBuffer;
            fBuffer = new BBitmap(bounds, B_RGBA32, true);
            fCanvas = new BView(bounds, "canvas", B_FOLLOW_NONE, B_WILL_DRAW);
            fBuffer->AddChild(fCanvas);
        }
        if (!fBuffer->Lock()) return;
        fCanvas->SetDrawingMode(B_OP_COPY);
        Paint(fCanvas);
        fCanvas->Sync();
        Finish(*fBuffer);
        fBuffer->Unlock();
        SetDrawingMode(B_OP_COPY);
        DrawBitmap(fBuffer, bounds, bounds);
        Sync();
    }

    virtual void Paint(BView* v) = 0;
    // (the picture painted, before it goes on the screen: for what changes its pixels, such as their alpha)
    virtual void Finish(BBitmap&) {}

    // Painted whole into the picture, only `area` of it put on the screen (for what moves often).
    void RedrawArea(BRect area) {
        if (fBuffer == nullptr || fBuffer->Bounds() != Bounds()) {
            Redraw();
            return;
        }
        if (!fBuffer->Lock()) return;
        fCanvas->SetDrawingMode(B_OP_COPY);
        Paint(fCanvas);
        fCanvas->Sync();
        Finish(*fBuffer);
        fBuffer->Unlock();
        SetDrawingMode(B_OP_COPY);
        DrawBitmap(fBuffer, area, area);
        Sync();
    }

protected:
    static void Raised(BView* v, BRect r, rgb_color fill, bool pressed = false) {
        v->SetHighColor(fill);
        v->FillRect(r);
        v->SetHighColor(pressed ? kPanelDark : kPanelLight);
        v->StrokeLine(r.LeftTop(), r.RightTop());
        v->StrokeLine(r.LeftTop(), r.LeftBottom());
        v->SetHighColor(pressed ? kPanelLight : kPanelDark);
        v->StrokeLine(r.LeftBottom(), r.RightBottom());
        v->StrokeLine(r.RightTop(), r.RightBottom());
    }

    // The two lines of a recess round an area: shade at the top and left, light at the bottom and right.
    static void Recess(BView* v, BRect r) {
        v->SetHighColor(kPanelDark);
        v->StrokeLine(r.LeftTop(), r.RightTop());
        v->StrokeLine(r.LeftTop(), r.LeftBottom());
        v->SetHighColor(kPanelLight);
        v->StrokeLine(r.LeftBottom(), r.RightBottom());
        v->StrokeLine(r.RightTop(), r.RightBottom());
        const BRect in = r.InsetByCopy(1, 1);
        v->SetHighColor(mix_color(kPanelDark, kEdge, 110));
        v->StrokeLine(in.LeftTop(), in.RightTop());
        v->StrokeLine(in.LeftTop(), in.LeftBottom());
    }

    // Something set into its panel: filled, with a recess round it.
    static void Sunken(BView* v, BRect r, rgb_color fill) {
        v->SetHighColor(fill);
        v->FillRect(r);
        Recess(v, r);
    }

    static void Text(BView* v, const char* text, float x, float baseline, float width, rgb_color color, rgb_color ground,
        bool bold = false, float size = 11.0f) {
        BFont font(bold ? be_bold_font : be_plain_font);
        font.SetSize(size);
        v->SetFont(&font);
        BString shown(text);
        font.TruncateString(&shown, B_TRUNCATE_END, width);
        v->SetHighColor(color);
        v->SetLowColor(ground);
        v->SetDrawingMode(B_OP_OVER);
        v->DrawString(shown.String(), BPoint(std::floor(x), std::floor(baseline)));
        v->SetDrawingMode(B_OP_COPY);
    }

    static void Icon(BView* v, const BBitmap* icon, BPoint at, float size = 16.0f) {
        if (icon == nullptr) return;
        v->SetDrawingMode(B_OP_ALPHA);
        v->SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
        v->DrawBitmap(icon, icon->Bounds(), BRect(at.x, at.y, at.x + size - 1, at.y + size - 1), B_FILTER_BITMAP_BILINEAR);
        v->SetDrawingMode(B_OP_COPY);
    }

private:
    BBitmap* fBuffer;
    BView* fCanvas;
};

// The 16 pixel icons, by file, kept: the lists are made again every few seconds.
class IconStore {
public:
    ~IconStore() { for (auto& icon : fIcons) delete icon.second; }
    const BBitmap* OfFile(const std::string& path) {
        auto found = fIcons.find(path);
        if (found != fIcons.end()) return found->second;
        BBitmap* bitmap = nullptr;
        entry_ref ref;
        BEntry entry(path.c_str(), true);
        if (entry.GetRef(&ref) == B_OK) {
            bitmap = new BBitmap(BRect(0, 0, 15, 15), B_RGBA32);
            if (BNodeInfo::GetTrackerIcon(&ref, bitmap, B_MINI_ICON) != B_OK) { delete bitmap; bitmap = nullptr; }
        }
        fIcons[path] = bitmap;
        return bitmap;
    }
    // The icon of a program of the menu: the one the user chose for it (as for a docked app), else the program's.
    const BBitmap* OfProgram(const std::string& path) {
        const std::string key = ChosenIconKeyOfPath(path);
        return key.empty() ? OfFile(path) : OfApp(key, path, std::string());
    }
    // The icon of a docked or running app: the one the user chose, a Windows program's saved one, else the program's.
    const BBitmap* OfApp(const std::string& key, const std::string& path, const std::string& wineIcon) {
        const uint32 stamp = key.empty() ? 0 : AppIconStamp(key);
        std::string name = "app:" + key + ":" + std::to_string(stamp) + ":" + wineIcon;
        if (stamp == 0 && wineIcon.empty()) return OfFile(path);
        auto found = fIcons.find(name);
        if (found != fIcons.end()) return found->second;
        BBitmap* bitmap = stamp != 0 ? BitmapFromIconData(AppIconData(key), 32) : nullptr;
        if (bitmap == nullptr && !wineIcon.empty()) {
            std::ifstream in(wineIcon.c_str(), std::ios::binary);
            char magic[4];
            int32 dims[2] = { 0, 0 };
            if (in.read(magic, 4) && memcmp(magic, "WICN", 4) == 0 && in.read(reinterpret_cast<char*>(dims), 8)
                && dims[0] > 0 && dims[1] > 0 && dims[0] <= 512 && dims[1] <= 512) {
                bitmap = new BBitmap(BRect(0, 0, dims[0] - 1, dims[1] - 1), B_RGBA32);
                for (int32 y = 0; y < dims[1]; ++y)
                    in.read(static_cast<char*>(bitmap->Bits()) + y * bitmap->BytesPerRow(), dims[0] * 4);
            }
        }
        if (bitmap == nullptr) return OfFile(path);
        fIcons[name] = bitmap;
        return bitmap;
    }
private:
    std::map<std::string, BBitmap*> fIcons;
};

// -------------------------------------------------------------------------
// The shelf
// -------------------------------------------------------------------------
struct ShelfItem {
    std::string label;
    std::string path;        // a program or a link to one (empty for a docked app)
    std::string dockKey;     // a docked app
    const BBitmap* icon = nullptr;
};

struct ShelfGroup {
    std::string title;       // empty: the docked apps, with no header
    std::vector<ShelfItem> items;
};

class ShelfView : public BufferedView {
public:
    explicit ShelfView(BRect frame) : BufferedView(frame, "qnx_shelf") {
        system_info info;
        if (get_system_info(&info) == B_OK) fCpus = info.cpu_count;
    }

    ~ShelfView() override { delete fWorldRunner; }

    void AttachedToWindow() override {
        Window()->SetPulseRate(500000);
        ReadPrograms();
        Sample();
        // (often: the system's workspace switcher is put in the World View, and kept clear of the shelf and the taskbar)
        BMessage tick('qxwv');
        fWorldRunner = new BMessageRunner(BMessenger(this), &tick, 100000);
    }

    void Pulse() override {
        Sample();
        const int32 changes = atomic_get(&gDockedChanges);
        if (changes != fDockedChanges || system_time() - fRead > 3000000) ReadPrograms();
        fDockedChanges = changes;
        UpdateMonitorTip();
        Redraw();
    }

    void Paint(BView* v) override {
        const BRect b = Bounds();
        v->SetHighColor(kPanel);
        v->FillRect(b);
        fHits.clear();

        // the panels at the bottom, from the bottom up
        float bottom = b.bottom;
        bottom = PaintWorldView(v, bottom);
        bottom = PaintPlayer(v, bottom);
        bottom = PaintMonitor(v, bottom);
        fListBottom = bottom;

        // the programs, scrolled by the wheel when there are more than fit
        BRegion clip(BRect(0, 0, b.right, bottom - 1));
        v->ConstrainClippingRegion(&clip);
        float y = 4 - fScroll;      // (below the recess's top)
        for (const ShelfGroup& group : fGroups) {
            if (!group.title.empty()) {
                const bool closed = Closed(group.title);
                y = Header(v, y, group.title, closed, y < bottom);
                if (closed) continue;
            }
            for (const ShelfItem& item : group.items) {
                const BRect row(1, y, b.right, y + kRowHeight - 1);
                if (row.bottom >= 0 && row.top < bottom) {
                    const bool hover = row.Contains(fPointer) && fPointer.y < bottom;
                    Raised(v, row, hover ? kHover : kPanel);
                    Icon(v, item.icon, BPoint(8, y + 4));
                    Text(v, item.label.c_str(), 33, y + 16, b.right - 39, kText, hover ? kHover : kPanel);
                    Hit hit;
                    hit.area = row & BRect(0, 0, b.right, bottom - 1);
                    hit.what = Hit::kItem;
                    hit.path = item.path;
                    hit.text = item.dockKey;
                    fHits.push_back(hit);
                }
                y += kRowHeight;
            }
        }
        fContent = y + fScroll + 4;
        v->ConstrainClippingRegion(nullptr);
        // the list is set into the bar: the bar's face round it, and a recess
        const BRect well(3, 2, b.right - 2, bottom - 3);
        v->SetHighColor(kPanel);
        v->FillRect(BRect(1, 0, well.left - 1, bottom - 1));
        v->FillRect(BRect(well.right + 1, 0, b.right, bottom - 1));
        v->FillRect(BRect(1, 0, b.right, well.top - 1));
        v->FillRect(BRect(1, well.bottom + 1, b.right, bottom - 1));
        Recess(v, well);
        v->SetHighColor(kEdge);
        v->StrokeLine(BPoint(0, 0), BPoint(0, b.bottom));
    }

    void MouseUp(BPoint where) override {
        if (!fDrag.active) return;
        const Drag drag = fDrag;
        fDrag = Drag();
        int32 to = -1;
        for (const Hit& hit : fHits)
            if (hit.what == Hit::kWorkspace && hit.area.Contains(where)) to = hit.number;
        if (!drag.moved) {
            activate_workspace(drag.from);
        } else if (to >= 0 && drag.window.team >= 0) {
            // where it was let go, in the screen's measure
            BRect cell;
            for (const Hit& hit : fHits)
                if (hit.what == Hit::kWorkspace && hit.number == to) cell = hit.area;
            const BRect screen = WallpaperFrame();
            // (the cells follow each other a cell and its line apart)
            const float across = cell.Width() + 1.0f, down = cell.Height() + 1.0f;
            BPoint moved(drag.window.frame.LeftTop());
            float dx = where.x - drag.pressed.x, dy = where.y - drag.pressed.y;
            if (to != drag.from) {     // from one cell to another: only the place within the cell counts
                dx -= std::floor(dx / across + 0.5f) * across;
                dy -= std::floor(dy / down + 0.5f) * down;
            }
            moved.x += dx * screen.Width() / across;
            moved.y += dy * screen.Height() / down;
            moved.x = std::floor(std::max(screen.left - drag.window.frame.Width() + 40, std::min(moved.x, screen.right - 40)));
            moved.y = std::floor(std::max(screen.top + 24, std::min(moved.y, screen.bottom - 60)));
            MoveRequest* request = new MoveRequest{ drag.window, drag.from, to, moved };
            const thread_id thread = spawn_thread(MoveWindowThread, "world view move", B_NORMAL_PRIORITY, request);
            if (thread < 0 || resume_thread(thread) != B_OK) delete request;
        }
        Redraw();
    }

    void MouseMoved(BPoint where, uint32 transit, const BMessage*) override {
        if (fDrag.active) {
            if (std::fabs(where.x - fDrag.pressed.x) + std::fabs(where.y - fDrag.pressed.y) > 3) fDrag.moved = true;
            fDrag.now = where;
            if (fDrag.moved && fDrag.window.team >= 0) Redraw();
            return;
        }
        const BPoint now = (transit == B_EXITED_VIEW || transit == B_OUTSIDE_VIEW) ? BPoint(-1, -1) : where;
        const int before = RowAt(fPointer), after = RowAt(now);
        fPointer = now;
        UpdateMonitorTip();
        if (before != after) Redraw();
    }

    void MouseDown(BPoint where) override {
        int32 buttons = 0;
        if (Window()->CurrentMessage() != nullptr) Window()->CurrentMessage()->FindInt32("buttons", &buttons);
        for (size_t i = fHits.size(); i-- > 0;) {
            const Hit hit = fHits[i];
            if (!hit.area.Contains(where)) continue;
            // a right click on a program: pin it to the top of the bar (and the dock of the default theme), or take it off
            if (hit.what == Hit::kItem && (buttons & B_SECONDARY_MOUSE_BUTTON) != 0) {
                ShowPinMenu(hit.path, hit.text, ConvertToScreen(where));
                return;
            }
            switch (hit.what) {
                case Hit::kHeader:
                    ToggleClosed(hit.text);
                    fScroll = 0;
                    Redraw();
                    break;
                case Hit::kItem:
                    if (!hit.text.empty()) {
                        DockedApp app;
                        {
                            BAutolock lock(gDockedLock);
                            for (const auto& docked : gDockedApps)
                                if (docked.Key() == hit.text) app = docked;
                        }
                        if (!app.path.empty()) LaunchDockedApp(app);
                    } else {
                        entry_ref ref;
                        BEntry entry(hit.path.c_str(), true);
                        if (entry.GetRef(&ref) == B_OK) be_roster->Launch(&ref);
                    }
                    break;
                case Hit::kPlayer:
                    PlayerCommand(static_cast<uint32>(hit.number));
                    break;
                case Hit::kWorkspace:
                    // a press on a window there may become a drag; a click goes to the workspace (see MouseUp())
                    fDrag = Drag();
                    fDrag.active = true;
                    fDrag.from = hit.number;
                    fDrag.pressed = fDrag.now = where;
                    for (const MiniWindow& window : fMiniWindows)      // (the front one is the last)
                        if (window.workspace == hit.number && window.area.Contains(where)) fDrag.window = window;
                    SetMouseEventMask(B_POINTER_EVENTS, B_LOCK_WINDOW_FOCUS);
                    break;
            }
            return;
        }
    }

    void MessageReceived(BMessage* message) override {
        if (message->what == 'qxwv') {
            HostWorldView();
        } else if (message->what == B_MOUSE_WHEEL_CHANGED) {
            float turn = 0;
            if (message->FindFloat("be:wheel_delta_y", &turn) == B_OK) {
                const float most = std::max(0.0f, fContent - fListBottom);
                fScroll = std::max(0.0f, std::min(most, fScroll + turn * kRowHeight * 2));
                Redraw();
            }
            return;
        }
        BView::MessageReceived(message);
    }

private:
    struct Hit {
        enum What { kHeader, kItem, kPlayer, kWorkspace };
        BRect area;
        What what = kItem;
        std::string path, text;
        int32 number = 0;
    };

    // A window shown small in the World View.
    struct MiniWindow {
        team_id team = -1;
        int32 workspace = 0;
        BRect area;          // in the shelf
        BRect frame;         // the window's own
        std::string title;
    };
    struct Drag {
        bool active = false, moved = false;
        int32 from = 0;
        BPoint pressed, now;
        MiniWindow window;   // team -1: none was pressed on
    };
    struct MoveRequest {
        MiniWindow window;
        int32 from, to;
        BPoint at;
    };

    // Puts a program's window on another workspace and moves it, through the window's own scripting.
    static int32 MoveWindowThread(void* data) {
        MoveRequest* request = static_cast<MoveRequest*>(data);
        BMessenger program(nullptr, request->window.team);
        BMessage count(B_COUNT_PROPERTIES), counted;
        count.AddSpecifier("Window");
        int32 windows = 0, found = -1;
        if (program.SendMessage(&count, &counted, 1000000, 1000000) == B_OK && counted.FindInt32("result", &windows) == B_OK) {
            // the window of that title, the one at that place when several have it
            for (int32 i = 0; i < windows; ++i) {
                BMessage ask(B_GET_PROPERTY), answer;
                ask.AddSpecifier("Title");
                ask.AddSpecifier("Window", i);
                const char* title = nullptr;
                if (program.SendMessage(&ask, &answer, 500000, 500000) != B_OK || answer.FindString("result", &title) != B_OK
                    || request->window.title != title) continue;
                if (found < 0) found = i;
                BMessage look(B_GET_PROPERTY), looked;
                look.AddSpecifier("Frame");
                look.AddSpecifier("Window", i);
                BRect frame;
                if (program.SendMessage(&look, &looked, 500000, 500000) == B_OK && looked.FindRect("result", &frame) == B_OK
                    && frame == request->window.frame) { found = i; break; }
            }
        }
        if (found >= 0) {
            if (request->to != request->from) {
                BMessage ask(B_GET_PROPERTY), answer;
                ask.AddSpecifier("Workspaces");
                ask.AddSpecifier("Window", found);
                int32 on = 0;
                if (program.SendMessage(&ask, &answer, 500000, 500000) == B_OK && answer.FindInt32("result", &on) == B_OK) {
                    const uint32 now = (static_cast<uint32>(on) & ~(1u << request->from)) | (1u << request->to);
                    BMessage set(B_SET_PROPERTY), done;
                    set.AddSpecifier("Workspaces");
                    set.AddSpecifier("Window", found);
                    set.AddInt32("data", static_cast<int32>(now));
                    program.SendMessage(&set, &done, 500000, 500000);
                }
            }
            BMessage set(B_SET_PROPERTY), done;
            set.AddSpecifier("Frame");
            set.AddSpecifier("Window", found);
            BRect frame = request->window.frame;
            frame.OffsetTo(request->at);
            set.AddRect("data", frame);
            program.SendMessage(&set, &done, 500000, 500000);
        }
        delete request;
        return 0;
    }

    // The menu of a right click on a program: its choice is a request to the dock, as the dock's own menu makes.
    struct PinMenu {
        DockRequest* request;     // null: this can't be pinned
        bool pinned;
        BPoint where;
    };

    static int32 PinMenuThread(void* data) {
        PinMenu* args = static_cast<PinMenu*>(data);
        PillPopupMenu* menu = new PillPopupMenu("PinPopup", false, false);
        BMenuItem* item = new BMenuItem(args->pinned ? "Unpin App" : "Pin App", new BMessage('pin '));
        item->SetEnabled(args->request != nullptr);
        menu->AddItem(item);
        BMenuItem* chosen = menu->Go(args->where, false, false);
        if (chosen != nullptr && args->request != nullptr) {
            SDL_Event event;
            SDL_zero(event);
            event.type = SDL_EVENT_WALLPAPER_CHANGED;
            event.user.code = 5;
            event.user.data1 = args->request;
            if (SDL_PushEvent(&event) != 1) delete args->request;
        } else {
            delete args->request;
        }
        delete menu;
        delete args;
        return B_OK;
    }

    // path: a program of the Deskbar's menu; dockKey: one that is pinned already (at the top of the bar)
    void ShowPinMenu(const std::string& path, const std::string& dockKey, BPoint where) {
        std::string key = dockKey;
        DockedApp app;
        bool program = false;
        if (key.empty()) {
            BEntry entry(path.c_str(), true);
            BPath at;
            struct stat info;
            if (entry.InitCheck() == B_OK && entry.GetStat(&info) == B_OK && S_ISREG(info.st_mode) && entry.GetPath(&at) == B_OK) {
                program = true;
                app.path = StableAppPath(at.Path());
                app.name = at.Leaf();
                BFile file(at.Path(), B_READ_ONLY);
                BAppFileInfo about(&file);
                char signature[B_MIME_TYPE_LENGTH];
                if (about.InitCheck() == B_OK && about.GetSignature(signature) == B_OK) app.signature = signature;
                key = app.Key();
            }
        }
        bool pinned = false;
        {
            BAutolock lock(gDockedLock);
            for (const auto& docked : gDockedApps)
                if (docked.Key() == key) pinned = true;
        }
        PinMenu* args = new PinMenu{ nullptr, pinned, where - BPoint(110.0f, 0.0f) };
        if (pinned || program) {
            args->request = new DockRequest();
            if (pinned) {
                args->request->key = key;
            } else {
                args->request->add = true;
                args->request->app = app;
            }
        }
        const thread_id thread = spawn_thread(PinMenuThread, "pin menu", B_DISPLAY_PRIORITY, args);
        if (thread < 0 || resume_thread(thread) != B_OK) {
            delete args->request;
            delete args;
        }
    }

    static bool Closed(const std::string& title) {
        BAutolock lock(gDockedLock);
        return gQnxClosedGroups.count(title) != 0;
    }

    static void ToggleClosed(const std::string& title) {
        {
            BAutolock lock(gDockedLock);
            if (gQnxClosedGroups.erase(title) == 0) gQnxClosedGroups.insert(title);
        }
        SaveConfiguration();
    }

    int RowAt(BPoint where) const {
        for (size_t i = 0; i < fHits.size(); ++i)
            if (fHits[i].what == Hit::kItem && fHits[i].area.Contains(where)) return static_cast<int>(i);
        return -1;
    }

    float Header(BView* v, float y, const std::string& title, bool closed, bool take) {
        const BRect row(1, y, Bounds().right, y + kHeaderHeight - 1);
        Raised(v, row, kPanel);
        v->SetHighColor(kText);
        v->StrokeLine(BPoint(7, y + 9), BPoint(13, y + 9));
        if (closed) v->StrokeLine(BPoint(10, y + 6), BPoint(10, y + 12));
        Text(v, title.c_str(), 19, y + 14, Bounds().right - 22, kText, kPanel, true);
        if (take) {
            Hit hit;
            hit.area = row;
            hit.what = Hit::kHeader;
            hit.text = title;
            fHits.push_back(hit);
        }
        return y + kHeaderHeight;
    }

    // The folders of the Deskbar's menu, and the docked apps above them.
    void ReadPrograms() {
        fRead = system_time();
        std::vector<ShelfGroup> groups;
        ShelfGroup pinned;
        {
            std::vector<DockedApp> docked;
            {
                BAutolock lock(gDockedLock);
                docked = gDockedApps;
            }
            for (const DockedApp& app : docked) {
                ShelfItem item;
                item.label = DockedLabel(app);
                item.dockKey = app.Key();
                item.icon = fIcons.OfApp(app.Key(), app.path, app.wineIcon);
                pinned.items.push_back(item);
            }
        }
        if (!pinned.items.empty()) groups.push_back(pinned);
        const struct { const char* folder; const char* title; } kinds[] = {
            { "Applications", "Applications" }, { "Preferences", "Configure" }, { "Demos", "Demos" } };
        const directory_which places[] = { B_SYSTEM_DATA_DIRECTORY, B_SYSTEM_NONPACKAGED_DATA_DIRECTORY,
            B_USER_DATA_DIRECTORY, B_USER_NONPACKAGED_DATA_DIRECTORY };
        for (const auto& kind : kinds) {
            std::map<std::string, std::string> found;      // by name, in order
            for (directory_which place : places) {
                BPath path;
                if (find_directory(place, &path) != B_OK || path.Append("deskbar/menu") != B_OK
                    || path.Append(kind.folder) != B_OK) continue;
                BDirectory folder(path.Path());
                BEntry entry;
                while (folder.GetNextEntry(&entry) == B_OK) {
                    char name[B_FILE_NAME_LENGTH];
                    BPath at;
                    if (entry.GetName(name) != B_OK || entry.GetPath(&at) != B_OK) continue;
                    if (IsReplacedProgram(at.Path())) found[kSummitGpuName] = kSummitGpuPath;
                    else found[name] = at.Path();
                }
            }
            if (found.empty()) continue;
            ShelfGroup group;
            group.title = kind.title;
            for (const auto& program : found) {
                ShelfItem item;
                item.label = program.first;
                item.path = program.second;
                item.icon = fIcons.OfProgram(program.second);
                group.items.push_back(item);
            }
            groups.push_back(group);
        }
        fGroups.swap(groups);
    }

    // what a monitor's bar stands for, told while the pointer rests on its row
    std::string MonitorText(int meter) const {
        auto size = [](double bytes) {
            BString text;
            if (bytes >= 1024.0 * 1024.0 * 1024.0) text.SetToFormat("%.1f GiB", bytes / (1024.0 * 1024.0 * 1024.0));
            else text.SetToFormat("%.0f MiB", bytes / (1024.0 * 1024.0));
            return std::string(text.String());
        };
        const int percent[4] = { static_cast<int>(fCpu * 100.0f + 0.5f), static_cast<int>(fMemory * 100.0f + 0.5f),
            static_cast<int>(fSwap * 100.0f + 0.5f), static_cast<int>(fDisk * 100.0f + 0.5f) };
        BString text;
        if (meter == 0) {
            text.SetToFormat("CPU: %d%% used\n%u processor%s", percent[0], static_cast<unsigned>(fCpus), fCpus == 1 ? "" : "s");
        } else if (meter == 2 && fSwapTotal <= 0) {
            text = "Swap: none set up";
        } else {
            const double used = meter == 1 ? fMemoryUsed : meter == 2 ? fSwapUsed : fDiskUsed;
            const double total = meter == 1 ? fMemoryTotal : meter == 2 ? fSwapTotal : fDiskTotal;
            BString name(meter == 1 ? "Memory" : meter == 2 ? "Swap" : "Disk");
            if (meter == 3 && !fDiskName.empty()) name << " \"" << fDiskName.c_str() << "\"";
            text.SetToFormat("%s: %d%% used\n%s of %s\n%s free", name.String(), percent[meter], size(used).c_str(),
                size(total).c_str(), size(std::max(0.0, total - used)).c_str());
        }
        return text.String();
    }

    // the tooltip of the monitor's row under the pointer (kept up to date while it rests there), or none
    void UpdateMonitorTip() {
        int over = -1;
        for (int i = 0; i < 4; ++i)
            if (fMeterRows[i].IsValid() && fMeterRows[i].Contains(fPointer)) over = i;
        if (over >= 0) {
            SetToolTip(MonitorText(over).c_str());
        } else if (fMonitorTipped) {
            SetToolTip(static_cast<const char*>(nullptr));
        }
        fMonitorTipped = over >= 0;
    }

    void Sample() {
        system_info info;
        if (get_system_info(&info) != B_OK) return;
        std::vector<cpu_info> cpus(info.cpu_count);
        if (get_cpu_info(0, info.cpu_count, cpus.data()) == B_OK) {
            bigtime_t active = 0;
            for (const cpu_info& cpu : cpus) active += cpu.active_time;
            const bigtime_t now = system_time();
            if (fSampled != 0 && now > fSampled)
                fCpu = std::max(0.0f, std::min(1.0f, static_cast<float>(active - fActive)
                    / (static_cast<float>(now - fSampled) * info.cpu_count)));
            fActive = active;
            fSampled = now;
        }
        fMemory = info.max_pages > 0 ? static_cast<float>(info.used_pages) / info.max_pages : 0.0f;
        fSwap = info.max_swap_pages > 0
            ? static_cast<float>(info.max_swap_pages - info.free_swap_pages) / info.max_swap_pages : 0.0f;
        fMemoryTotal = static_cast<double>(info.max_pages) * B_PAGE_SIZE;
        fMemoryUsed = static_cast<double>(info.used_pages) * B_PAGE_SIZE;
        fSwapTotal = static_cast<double>(info.max_swap_pages) * B_PAGE_SIZE;
        fSwapUsed = static_cast<double>(info.max_swap_pages - info.free_swap_pages) * B_PAGE_SIZE;
        BVolume boot;
        BVolumeRoster().GetBootVolume(&boot);
        if (boot.Capacity() > 0) {
            fDisk = 1.0f - static_cast<float>(boot.FreeBytes()) / boot.Capacity();
            fDiskTotal = static_cast<double>(boot.Capacity());
            fDiskUsed = static_cast<double>(boot.Capacity() - boot.FreeBytes());
            char name[B_FILE_NAME_LENGTH];
            if (boot.GetName(name) == B_OK) fDiskName = name;
        }
    }

    float PaintMonitor(BView* v, float bottom) {
        const bool closed = Closed("System Monitor");
        const float height = kHeaderHeight + (closed ? 0.0f : 4 * 18.0f + 4.0f);
        float y = bottom - height + 1;
        y = Header(v, y, "System Monitor", closed, true);
        for (BRect& row : fMeterRows) row = BRect();
        if (!closed) {
            const struct { const char* label; float level; } meters[] = {
                { "CPU", fCpu }, { "Mem", fMemory }, { "Swap", fSwap }, { "Disk", fDisk } };
            y += 3;
            for (const auto& meter : meters) {
                fMeterRows[&meter - meters] = BRect(1, y - 1, Bounds().right, y + 16);
                MonitorPicture(v, meter.label, BPoint(7, y + 2));
                const BRect well(26, y + 1, Bounds().right - 6, y + 15);
                Sunken(v, well, kWell);
                if (meter.level > 0.005f) {
                    BRect fill = well.InsetByCopy(2, 2);
                    fill.right = fill.left + std::floor(fill.Width() * meter.level);
                    v->SetHighColor(kMeter);
                    v->FillRect(fill);
                }
                BString share;
                share << static_cast<int32>(meter.level * 100.0f + 0.5f) << "%";
                Text(v, share.String(), well.right - 30, y + 12, 30, kText, kWell, false, 10.0f);
                y += 18;
            }
        }
        return bottom - height;
    }

    // The pictures beside the system monitor's bars, 13 pixels square: a processor, a memory module, the swap file (a
    // page going to and fro) and a disk.
    static void MonitorPicture(BView* v, const char* what, BPoint at) {
        const float x = std::floor(at.x), y = std::floor(at.y);
        auto box = [v, x, y](float left, float top, float right, float bottom, rgb_color color) {
            v->SetHighColor(color);
            v->FillRect(BRect(x + left, y + top, x + right, y + bottom));
        };
        const rgb_color ink = kText, pin = mix_color(kText, kPanel, 110);
        const rgb_color chip = { 70, 74, 84, 255 }, shine = { 150, 160, 180, 255 }, board = { 62, 128, 82, 255 },
            gold = { 214, 176, 66, 255 }, metal = { 168, 174, 184, 255 }, lamp = { 70, 200, 90, 255 },
            paper = { 244, 244, 240, 255 }, arrow = { 54, 104, 190, 255 };
        if (std::strcmp(what, "CPU") == 0) {
            for (float i = 3; i <= 9; i += 3) {
                box(i, 0, i, 12, pin);
                box(0, i, 12, i, pin);
            }
            box(2, 2, 10, 10, chip);
            box(4, 4, 8, 8, shine);
        } else if (std::strcmp(what, "Mem") == 0) {
            box(0, 3, 12, 9, board);
            for (float i = 1; i <= 9; i += 4) box(i, 4, i + 2, 7, chip);
            for (float i = 1; i <= 11; i += 2) box(i, 10, i, 11, gold);
        } else if (std::strcmp(what, "Swap") == 0) {
            box(1, 0, 8, 12, ink);
            box(2, 1, 7, 11, paper);
            box(5, 3, 11, 4, arrow);
            box(10, 2, 10, 5, arrow);
            box(5, 8, 11, 9, arrow);
            box(6, 7, 6, 10, arrow);
        } else {
            box(0, 2, 12, 10, ink);
            box(1, 3, 11, 6, metal);
            box(1, 7, 11, 9, chip);
            box(9, 8, 10, 8, lamp);
        }
    }

    // The chosen program (Config > Themes). SuperMusicThingy is told what to do as the dock's own menu for it tells it;
    // another is asked through the scripting of its window, which MediaPlayer has; one without it is only brought up.
    static void PlayerCommand(uint32 command) {
        const std::string signature = QnxMediaApp();
        const bool superMusic = strcasecmp(signature.c_str(), kSuperMusicSignature) == 0;
        const bool running = be_roster->IsRunning(signature.c_str());
        if (!running && be_roster->Launch(signature.c_str()) != B_OK) return;
        BMessenger player(signature.c_str());
        if (!player.IsValid()) return;
        if (superMusic) {
            BMessage message(command);
            if (command == 'atry') message.AddString("target_tab", "radio");
            player.SendMessage(&message);
            return;
        }
        if (!running) return;      // (it has only just started, with nothing to play yet)
        const char* property = command == 'paus' ? "TogglePlaying" : command == 'stop' ? "Stop"
            : command == 'next' ? "Next" : nullptr;
        if (property != nullptr) {
            BMessage message(B_EXECUTE_PROPERTY), reply;
            message.AddSpecifier(property);
            message.AddSpecifier("Window", static_cast<int32>(0));
            int32 error = B_OK;
            if (player.SendMessage(&message, &reply, 300000, 300000) == B_OK && reply.what != B_MESSAGE_NOT_UNDERSTOOD
                && (reply.FindInt32("error", &error) != B_OK || error == B_OK)) return;
        }
        be_roster->ActivateApp(be_roster->TeamFor(signature.c_str()));
    }

    float PaintPlayer(BView* v, float bottom) {
        const bool closed = Closed("CD Player");
        const float height = kHeaderHeight + (closed ? 0.0f : 30.0f);
        float y = bottom - height + 1;
        y = Header(v, y, "CD Player", closed, true);
        if (!closed) {
            // (the third button: shuffle for SuperMusicThingy, the next track for another program)
            const bool superMusic = strcasecmp(QnxMediaApp().c_str(), kSuperMusicSignature) == 0;
            const uint32 commands[] = { 'paus', 'stop', static_cast<uint32>(superMusic ? 'shuf' : 'next'), 'atry' };
            const float width = std::floor((Bounds().right - 12) / 4);
            for (int i = 0; i < 4; ++i) {
                const BRect button(6 + i * width, y + 4, 6 + (i + 1) * width - 3, y + 25);
                Raised(v, button, kPanel);
                const float cx = std::floor((button.left + button.right) / 2), cy = std::floor((button.top + button.bottom) / 2);
                v->SetHighColor(kText);
                if (i == 0) {             // play / pause
                    v->FillTriangle(BPoint(cx - 8, cy - 5), BPoint(cx - 2, cy), BPoint(cx - 8, cy + 5));
                    v->FillRect(BRect(cx + 1, cy - 5, cx + 3, cy + 5));
                    v->FillRect(BRect(cx + 6, cy - 5, cx + 8, cy + 5));
                } else if (i == 1) {      // stop
                    v->FillRect(BRect(cx - 5, cy - 5, cx + 5, cy + 5));
                } else if (i == 2 && !superMusic) {      // next track
                    v->FillTriangle(BPoint(cx - 7, cy - 5), BPoint(cx - 2, cy), BPoint(cx - 7, cy + 5));
                    v->FillTriangle(BPoint(cx - 1, cy - 5), BPoint(cx + 4, cy), BPoint(cx - 1, cy + 5));
                    v->FillRect(BRect(cx + 5, cy - 5, cx + 7, cy + 5));
                } else if (i == 2) {      // shuffle
                    v->StrokeLine(BPoint(cx - 7, cy - 4), BPoint(cx + 5, cy + 4));
                    v->StrokeLine(BPoint(cx - 7, cy + 4), BPoint(cx + 5, cy - 4));
                    v->FillTriangle(BPoint(cx + 4, cy - 7), BPoint(cx + 8, cy - 4), BPoint(cx + 4, cy - 1));
                    v->FillTriangle(BPoint(cx + 4, cy + 1), BPoint(cx + 8, cy + 4), BPoint(cx + 4, cy + 7));
                } else {                  // open the player
                    v->FillTriangle(BPoint(cx - 6, cy + 1), BPoint(cx, cy - 6), BPoint(cx + 6, cy + 1));
                    v->FillRect(BRect(cx - 6, cy + 4, cx + 6, cy + 5));
                }
                Hit hit;
                hit.area = button;
                hit.what = Hit::kPlayer;
                hit.number = commands[i];
                fHits.push_back(hit);
            }
        }
        return bottom - height;
    }

    // The workspaces, small, with the windows that are on them.
    float PaintWorldView(BView* v, float bottom) {
        const bool closed = Closed("World View");
        uint32 columns = 0, rows = 0;
        BPrivate::get_workspaces_layout(&columns, &rows);
        if (columns == 0 || rows == 0) return bottom;
        const BRect screen = BScreen(B_MAIN_SCREEN_ID).Frame();
        const float cellWidth = std::floor((Bounds().right - 10) / columns);
        const float cellHeight = std::floor(cellWidth * (screen.Height() + 1) / (screen.Width() + 1));
        const float height = kHeaderHeight + (closed ? 0.0f : rows * cellHeight + 9.0f);
        float y = bottom - height + 1;
        y = Header(v, y, "World View", closed, true);
        fWorldPlace = BRect();
        if (closed) return bottom - height;
        // the system's switcher is a view of its own, put here by HostWorldView()
        if (NativeWorldView()) {
            fWorldPlace.Set(5, y + 4, 5 + columns * cellWidth - 1, y + 4 + rows * cellHeight - 1);
            fMiniWindows.clear();
            return bottom - height;
        }
        const int32 current = current_workspace();
        fMiniWindows.clear();
        for (int32 i = 0; i < static_cast<int32>(columns * rows) && i < count_workspaces(); ++i) {
            const float left = 5 + (i % columns) * cellWidth, top = y + 4 + (i / columns) * cellHeight;
            const BRect cell(left, top, left + cellWidth - 1, top + cellHeight - 1);
            v->SetHighColor(i == current ? kCurrent : kBlue);
            v->FillRect(cell);
            int32* tokens = nullptr;
            int32 count = 0;
            BPrivate::get_window_order(i, &tokens, &count);
            for (int32 w = count - 1; tokens != nullptr && w >= 0; --w) {
                client_window_info* info = get_window_info(tokens[w]);
                if (info == nullptr) continue;
                if (info->feel == B_NORMAL_WINDOW_FEEL && !info->is_mini && info->show_hide_level <= 0) {
                    const float across = cell.Width() / screen.Width(), down = cell.Height() / screen.Height();
                    BRect window(left + info->window_left * across, top + info->window_top * down,
                        left + info->window_right * across, top + info->window_bottom * down);
                    window = window & cell;
                    const bool dragged = fDrag.active && fDrag.moved && fDrag.window.team == info->team
                        && fDrag.from == i && fDrag.window.title == info->name;
                    if (window.IsValid() && !dragged) {
                        // (only a program's own windows can be taken: not those of this one)
                        if (info->team != be_app->Team()) {
                            MiniWindow mini;
                            mini.team = info->team;
                            mini.workspace = i;
                            mini.area = window;
                            mini.frame.Set(info->window_left, info->window_top, info->window_right, info->window_bottom);
                            mini.title = info->name;
                            fMiniWindows.push_back(mini);
                        }
                        v->SetHighColor(kMiniWindow);
                        v->FillRect(window);
                        v->SetHighColor(kEdge);
                        v->StrokeRect(window);
                    }
                }
                free(info);
            }
            free(tokens);
            v->SetHighColor(i == current ? kCellRim : kEdge);
            v->StrokeRect(cell);
            Hit hit;
            hit.area = cell;
            hit.what = Hit::kWorkspace;
            hit.number = i;
            fHits.push_back(hit);
        }
        // the window being dragged goes with the pointer
        if (fDrag.active && fDrag.moved && fDrag.window.team >= 0) {
            const BRect held = fDrag.window.area.OffsetByCopy(fDrag.now.x - fDrag.pressed.x, fDrag.now.y - fDrag.pressed.y);
            v->SetHighColor(kMiniWindow);
            v->FillRect(held);
            v->SetHighColor(kText);
            v->StrokeRect(held);
        }
        return bottom - height;
    }

    void HostWorldView() {
        BPoint where;
        uint32 buttons = 0;
        GetMouse(&where, &buttons, false);
        // (never while a button is held: a window may be being dragged from workspace to workspace in it)
        if (buttons == 0
            && ShellWidgets::Host(this, fWorldView, NativeWorldView() ? fWorldPlace : BRect(), true)) fPatched = 0;
        if (fWorldView != nullptr && system_time() - fPatched > 200000) {
            fPatched = system_time();
            const BRect screen = PrimaryFrame();
            const BRect bar(screen.left, screen.bottom - kBarHeight + 1, screen.right, screen.bottom);
            ReadWorkspaceContents(Window()->Frame(), bar);
            ApplyWorkspacePatches(fWorldView, fWorldView->Bounds());
        }
    }

    BMessageRunner* fWorldRunner = nullptr;
    BView* fWorldView = nullptr;       // the system's switcher, while it is chosen (a child, deleted with the shelf)
    BRect fWorldPlace;
    bigtime_t fPatched = 0;
    std::vector<MiniWindow> fMiniWindows;
    Drag fDrag;
    IconStore fIcons;
    std::vector<ShelfGroup> fGroups;
    std::vector<Hit> fHits;
    BPoint fPointer = BPoint(-1, -1);
    float fScroll = 0, fContent = 0, fListBottom = 0;
    bigtime_t fRead = 0, fSampled = 0, fActive = 0;
    int32 fDockedChanges = 0;
    uint32 fCpus = 1;
    float fCpu = 0, fMemory = 0, fSwap = 0, fDisk = 0;
    double fMemoryUsed = 0, fMemoryTotal = 0, fSwapUsed = 0, fSwapTotal = 0, fDiskUsed = 0, fDiskTotal = 0;   // bytes
    std::string fDiskName;
    BRect fMeterRows[4];
    bool fMonitorTipped = false;
};

// -------------------------------------------------------------------------
// Menus, in Photon's look (hDesktop's own: Haiku's would be drawn in whatever look is installed for menus)
// -------------------------------------------------------------------------
static const float kMenuRow = 20.0f, kMenuGap = 8.0f;

struct MenuEntry {
    std::string label;
    std::string folder;     // a folder: its content is a submenu
    std::string program;    // a program (or a link to one) to start
    uint32 command = 0;     // or a message for the taskbar ...
    int32 value = 0;        // ... with this number
    bool separator = false;
    const BBitmap* icon = nullptr;
};

// The entries of a folder of the Deskbar's menu, by name.
static std::vector<MenuEntry> FolderEntries(const std::string& path, IconStore& icons) {
    std::map<std::string, MenuEntry> found;
    BDirectory folder(path.c_str());
    BEntry entry;
    while (folder.GetNextEntry(&entry) == B_OK) {
        char name[B_FILE_NAME_LENGTH];
        BPath at;
        if (entry.GetName(name) != B_OK || entry.GetPath(&at) != B_OK) continue;
        MenuEntry item;
        item.label = name;
        BEntry target(at.Path(), true);
        if (target.IsDirectory()) item.folder = at.Path();
        else item.program = PreferredProgram(at.Path());
        if (item.program == kSummitGpuPath) item.label = kSummitGpuName;
        item.icon = item.folder.empty() ? icons.OfProgram(at.Path()) : icons.OfFile(at.Path());
        found[item.label] = item;
    }
    std::vector<MenuEntry> entries;
    for (const auto& item : found) entries.push_back(item.second);
    return entries;
}

class MenuPanel : public BufferedView {
public:
    MenuPanel(BRect frame, const std::vector<MenuEntry>& entries)
        : BufferedView(frame, "qnx_menu"), fEntries(entries) {}

    static float HeightOf(const std::vector<MenuEntry>& entries) {
        float height = 6.0f;
        for (const MenuEntry& entry : entries) height += entry.separator ? kMenuGap : kMenuRow;
        return height;
    }

    static float WidthOf(const std::vector<MenuEntry>& entries) {
        BFont font(be_plain_font);
        font.SetSize(11.0f);
        float widest = 120.0f;
        for (const MenuEntry& entry : entries) widest = std::max(widest, font.StringWidth(entry.label.c_str()) + 56.0f);
        return std::ceil(std::min(widest, 360.0f));
    }

    void Paint(BView* v) override {
        const BRect b = Bounds();
        Raised(v, b, kPanel);
        v->SetHighColor(kEdge);
        v->StrokeRect(b);
        float y = 3.0f - fScroll;
        for (size_t i = 0; i < fEntries.size(); ++i) {
            const MenuEntry& entry = fEntries[i];
            if (entry.separator) {
                v->SetHighColor(kPanelDark);
                v->StrokeLine(BPoint(4, y + 3), BPoint(b.right - 4, y + 3));
                v->SetHighColor(kPanelLight);
                v->StrokeLine(BPoint(4, y + 4), BPoint(b.right - 4, y + 4));
                y += kMenuGap;
                continue;
            }
            const bool lit = static_cast<int32>(i) == fLit;
            if (lit) {
                v->SetHighColor(kSelect);
                v->FillRect(BRect(2, y, b.right - 2, y + kMenuRow - 1));
            }
            Icon(v, entry.icon, BPoint(8, y + 2));
            if (entry.command == 'qxrb' || entry.command == 'qxsd') PowerIcon(v, BPoint(16, y + 10), entry.command == 'qxrb');
            if (entry.command == 'qxlk' || entry.command == 'qxlo' || entry.command == 'qxsp')
                SessionSign(v, BPoint(16, y + 10), entry.command, 5.5f, rgb_color{ 60, 70, 90, 255 });
            Text(v, entry.label.c_str(), 30, y + 14, b.right - 46, kText, lit ? kSelect : kPanel);
            if (!entry.folder.empty()) {
                v->SetHighColor(kText);
                v->FillTriangle(BPoint(b.right - 11, y + 6), BPoint(b.right - 6, y + 10), BPoint(b.right - 11, y + 14));
            }
            y += kMenuRow;
        }
    }

    // The pictures of Reboot (an arrow round a circle) and Shutdown (the power sign), 13 pixels about their middle.
    static void PowerIcon(BView* v, BPoint middle, bool reboot) {
        v->SetPenSize(2.0f);
        v->SetDrawingMode(B_OP_OVER);
        v->SetFlags(v->Flags() | B_SUBPIXEL_PRECISE);
        v->SetHighColor(reboot ? rgb_color{ 40, 110, 200, 255 } : rgb_color{ 200, 44, 32, 255 });
        if (reboot) {
            v->StrokeArc(middle, 5.0f, 5.0f, 40.0f, 285.0f);
            v->FillTriangle(middle + BPoint(2, -6), middle + BPoint(7, -5), middle + BPoint(3, 0));
        } else {
            v->StrokeArc(middle, 5.0f, 5.0f, 125.0f, 290.0f);
            v->StrokeLine(middle + BPoint(0, -7), middle + BPoint(0, -1));
        }
        v->SetPenSize(1.0f);
        v->SetDrawingMode(B_OP_COPY);
    }

    // The entry at a point of the view, -1: none.
    int32 EntryAt(BPoint where) const {
        float y = 3.0f - fScroll;
        for (size_t i = 0; i < fEntries.size(); ++i) {
            const float height = fEntries[i].separator ? kMenuGap : kMenuRow;
            if (where.y >= y && where.y < y + height) return fEntries[i].separator ? -1 : static_cast<int32>(i);
            y += height;
        }
        return -1;
    }

    float TopOf(int32 entry) const {
        float y = 3.0f - fScroll;
        for (int32 i = 0; i < entry; ++i) y += fEntries[i].separator ? kMenuGap : kMenuRow;
        return y;
    }

    // (the window locked)
    void SetLit(int32 entry) {
        if (entry == fLit) return;
        fLit = entry;
        Redraw();
    }

    void Scroll(float by) {
        const float most = std::max(0.0f, HeightOf(fEntries) - Bounds().Height() - 1);
        fScroll = std::max(0.0f, std::min(most, fScroll + by));
        Redraw();
    }

    const MenuEntry& Entry(int32 i) const { return fEntries[i]; }

private:
    std::vector<MenuEntry> fEntries;
    int32 fLit = -1;
    float fScroll = 0;
};

static BMessenger gOpenMenu;
static bigtime_t gMenuClosed = 0;

// The first menu's window runs the whole menu: its view is given every move and click of the pointer, wherever it is, and
// opens and closes the submenus' windows, which only show.
class MenuRoot : public MenuPanel {
public:
    MenuRoot(BRect frame, const std::vector<MenuEntry>& entries, const BMessenger& target, IconStore* icons)
        : MenuPanel(frame, entries), fTarget(target), fIcons(icons) {}

    void AttachedToWindow() override {
        SetEventMask(B_POINTER_EVENTS, B_NO_POINTER_HISTORY);
        fOpened = system_time();
    }

    void MouseMoved(BPoint where, uint32, const BMessage*) override {
        const BPoint screen = ConvertToScreen(where);
        int32 level = -1, entry = -1;
        MenuPanel* panel = Find(screen, level, entry);
        if (panel == nullptr || entry < 0) return;
        Lit(panel, entry);
        // the submenu of this entry, in place of any that were open further on
        if (level < static_cast<int32>(fSubs.size()) && fSubs[level].entry == entry) return;
        CloseAfter(level);
        const MenuEntry& chosen = panel->Entry(entry);
        if (chosen.folder.empty()) return;
        const std::vector<MenuEntry> entries = FolderEntries(chosen.folder, *fIcons);
        if (entries.empty()) return;
        BRect parent = level == 0 ? Window()->Frame() : fSubs[level - 1].window->Frame();
        float top = parent.top + 0.0f;
        if (panel->LockLooper()) { top += panel->TopOf(entry) - 3.0f; panel->UnlockLooper(); }
        const BRect screenFrame = PrimaryFrame();
        const float width = WidthOf(entries);
        const float height = std::min(HeightOf(entries), screenFrame.Height() - kBarHeight - 8);
        float left = parent.right - 2;
        if (left + width > screenFrame.right) left = parent.left - width + 2;
        top = std::max(screenFrame.top + 2, std::min(top, screenFrame.bottom - kBarHeight - height - 2));
        const BRect frame(left, top, left + width - 1, top + height - 1);
        Sub sub;
        sub.entry = entry;
        sub.window = NewWindow(frame);
        sub.view = new MenuPanel(frame.OffsetToCopy(B_ORIGIN), entries);
        sub.window->AddChild(sub.view);
        sub.window->Show();
        fSubs.push_back(sub);
    }

    void MouseDown(BPoint where) override {
        int32 level = -1, entry = -1;
        if (Find(ConvertToScreen(where), level, entry) == nullptr) Close();    // a click elsewhere
        else fPressed = true;
    }

    void MouseUp(BPoint where) override {
        // (the release of the click that opened the menu chooses nothing)
        if (!fPressed && system_time() - fOpened < 400000) return;
        fPressed = false;
        int32 level = -1, entry = -1;
        MenuPanel* panel = Find(ConvertToScreen(where), level, entry);
        if (panel == nullptr || entry < 0) return;
        const MenuEntry chosen = panel->Entry(entry);
        if (!chosen.folder.empty()) return;
        if (!chosen.program.empty()) {
            entry_ref ref;
            BEntry program(chosen.program.c_str(), true);
            if (program.GetRef(&ref) == B_OK) be_roster->Launch(&ref);
        } else if (chosen.command != 0) {
            BMessage message(chosen.command);
            message.AddInt32("team", chosen.value);
            fTarget.SendMessage(&message);
        }
        Close();
    }

    void MessageReceived(BMessage* message) override {
        if (message->what == B_MOUSE_WHEEL_CHANGED) {
            float turn = 0;
            BPoint where;
            uint32 buttons = 0;
            GetMouse(&where, &buttons, false);
            int32 level = -1, entry = -1;
            MenuPanel* panel = Find(ConvertToScreen(where), level, entry);
            if (panel != nullptr && message->FindFloat("be:wheel_delta_y", &turn) == B_OK && panel->LockLooper()) {
                CloseAfter(level);
                panel->Scroll(turn * kMenuRow * 3);
                panel->UnlockLooper();
            }
            return;
        }
        MenuPanel::MessageReceived(message);
    }

    void DetachedFromWindow() override { CloseAfter(0); }

    static BWindow* NewWindow(BRect frame) {
        return new BWindow(frame, SHELL_NAME " menu", B_NO_BORDER_WINDOW_LOOK, B_FLOATING_ALL_WINDOW_FEEL,
            B_NOT_MOVABLE | B_NOT_RESIZABLE | B_NOT_ZOOMABLE | B_AVOID_FOCUS | B_WILL_ACCEPT_FIRST_CLICK, B_ALL_WORKSPACES);
    }

private:
    struct Sub { int32 entry; BWindow* window; MenuPanel* view; };

    // The menu under a point of the screen, the last opened first: its place in the row of menus and the entry there.
    MenuPanel* Find(BPoint screen, int32& level, int32& entry) {
        for (int32 i = static_cast<int32>(fSubs.size()) - 1; i >= -1; --i) {
            BWindow* window = i < 0 ? Window() : fSubs[i].window;
            MenuPanel* panel = i < 0 ? static_cast<MenuPanel*>(this) : fSubs[i].view;
            if (!window->Lock()) continue;
            const bool there = window->Frame().Contains(screen);
            if (there) entry = panel->EntryAt(panel->ConvertFromScreen(screen));
            window->Unlock();
            if (there) {
                level = i + 1;
                return panel;
            }
        }
        return nullptr;
    }

    void Lit(MenuPanel* panel, int32 entry) {
        if (panel->LockLooper()) {
            panel->SetLit(entry);
            panel->UnlockLooper();
        }
    }

    // Closes the submenus opened from the menu at that level and further on.
    void CloseAfter(int32 level) {
        while (static_cast<int32>(fSubs.size()) > level) {
            if (fSubs.back().window->Lock()) fSubs.back().window->Quit();
            fSubs.pop_back();
        }
    }

    void Close() {
        gMenuClosed = system_time();
        Window()->PostMessage(B_QUIT_REQUESTED);
    }

    std::vector<Sub> fSubs;
    BMessenger fTarget;
    IconStore* fIcons;
    bigtime_t fOpened = 0;
    bool fPressed = false;
};

static void CloseMenu() {
    if (gOpenMenu.IsValid()) gOpenMenu.SendMessage(B_QUIT_REQUESTED);
    gOpenMenu = BMessenger();
}

// Opens a menu above the taskbar, its left edge at x.
static void OpenMenu(const std::vector<MenuEntry>& entries, float x, float bottom, const BMessenger& target, IconStore* icons,
    float most = 100000.0f) {
    CloseMenu();
    const BRect screen = PrimaryFrame();
    const float width = MenuPanel::WidthOf(entries), height = std::min(MenuPanel::HeightOf(entries), most);
    x = std::max(screen.left, std::min(x, screen.right - width));
    const BRect frame(x, bottom - height, x + width - 1, bottom - 1);
    BWindow* window = MenuRoot::NewWindow(frame);
    window->AddChild(new MenuRoot(frame.OffsetToCopy(B_ORIGIN), entries, target, icons));
    gOpenMenu = BMessenger(window);
    window->Show();
}

// -------------------------------------------------------------------------
// The taskbar
// -------------------------------------------------------------------------
struct Task {
    team_id team;
    std::string name;
    const BBitmap* icon;
    bool active;
    std::string key;         // what a docked app of this program is known by
};

struct TrayPicture {
    int32 id;
    std::string name;
    BRect area;
};

// -------------------------------------------------------------------------
// Title overlays: a program's windows listed over its button, to pick the one to bring up
// -------------------------------------------------------------------------
struct TitleRow {
    int32 token;
    std::string title;
    bool minimized;
    uint32 workspaces;
};

static std::vector<TitleRow> WindowsOf(team_id team) {
    std::vector<TitleRow> rows;
    int32 count = 0;
    int32* tokens = get_token_list(team, &count);
    for (int32 i = 0; tokens != nullptr && i < count; ++i) {
        client_window_info* window = get_window_info(tokens[i]);
        if (window == nullptr) continue;
        if (window->feel == B_NORMAL_WINDOW_FEEL && window->name[0] != '\0' && strcmp(window->name, "Tracker status") != 0
            && (window->show_hide_level <= 0 || window->is_mini))
            rows.push_back(TitleRow{ window->server_token, window->name, window->is_mini != 0, window->workspaces });
        free(window);
    }
    free(tokens);
    std::sort(rows.begin(), rows.end(), [](const TitleRow& a, const TitleRow& b) {
        return strcasecmp(a.title.c_str(), b.title.c_str()) < 0;
    });
    return rows;
}

static const float kTitleRow = 24.0f;

class TitleListView : public BufferedView {
public:
    TitleListView(BRect frame, const std::vector<TitleRow>& rows, const BBitmap* icon)
        : BufferedView(frame, "hdesktop_titles"), fRows(rows), fIcon(icon != nullptr ? new BBitmap(icon) : nullptr) {}

    void Paint(BView* v) override {
        const BRect b = Bounds();
        v->SetHighColor(kPanel);
        v->FillRect(b);
        v->SetHighColor(kEdge);
        v->StrokeRect(b);
        for (size_t i = 0; i < fRows.size(); ++i) {
            const float y = 3 + i * kTitleRow;
            const bool lit = static_cast<int32>(i) == fLit;
            if (lit) {
                v->SetHighColor(kSelect);
                v->FillRect(BRect(2, y, b.right - 2, y + kTitleRow - 1));
            }
            Icon(v, fIcon.get(), BPoint(8, y + 4));
            // (a window that is minimized has its title in a weaker colour)
            const rgb_color ground = lit ? kSelect : kPanel;
            const rgb_color text = fRows[i].minimized ? mix_color(kText, ground, 110) : kText;
            Text(v, fRows[i].title.c_str(), 30, y + 16, b.right - 36, text, ground);
        }
    }

    void MouseMoved(BPoint where, uint32 transit, const BMessage*) override {
        const int32 at = transit == B_EXITED_VIEW || transit == B_OUTSIDE_VIEW ? -1 : RowAt(where);
        if (at == fLit) return;
        fLit = at;
        Redraw();
    }

    void MouseDown(BPoint where) override {
        const int32 at = RowAt(where);
        if (at < 0) return;
        const TitleRow& row = fRows[at];
        // to the window's workspace if it is not on this one, then the window up and to the front
        if (row.workspaces != 0 && (row.workspaces & (1u << current_workspace())) == 0) {
            for (int32 i = 0; i < 32; ++i) {
                if ((row.workspaces & (1u << i)) == 0) continue;
                activate_workspace(i);
                break;
            }
        }
        do_window_action(row.token, B_BRING_TO_FRONT, BRect(), false);
        Window()->PostMessage(B_QUIT_REQUESTED);
    }

private:
    int32 RowAt(BPoint where) const {
        const int32 at = static_cast<int32>(std::floor((where.y - 3) / kTitleRow));
        return where.x >= 0 && where.x <= Bounds().right && at >= 0 && at < static_cast<int32>(fRows.size()) ? at : -1;
    }

    std::vector<TitleRow> fRows;
    std::unique_ptr<BBitmap> fIcon;
    int32 fLit = -1;
};

static BMessenger gTitleList;

static void CloseTitleList() {
    if (gTitleList.IsValid()) gTitleList.SendMessage(B_QUIT_REQUESTED);
    gTitleList = BMessenger();
}

// Tracker is not quit like a program, which would take the desktop with it until it starts again: its folder windows are
// closed, one by one (not the desktop itself, nor what it keeps hidden).
static int32 CloseTrackerWindows(void*) {
    BMessenger tracker("application/x-vnd.Be-TRAK");
    BMessage ask(B_COUNT_PROPERTIES), answer;
    ask.AddSpecifier("Window");
    int32 count = 0;
    if (tracker.SendMessage(&ask, &answer, 500000, 500000) != B_OK || answer.FindInt32("result", &count) != B_OK) return 0;
    for (int32 i = count - 1; i >= 0; --i) {
        auto get = [&tracker, i](const char* property, BMessage& reply) {
            BMessage message(B_GET_PROPERTY);
            message.AddSpecifier(property);
            message.AddSpecifier("Window", i);
            return tracker.SendMessage(&message, &reply, 500000, 500000) == B_OK;
        };
        BMessage feel, hidden, mini, title;
        uint32 kind = 0;
        int32 value = 0;
        bool isHidden = false, isMinimized = false;
        const char* name = nullptr;
        if (!get("Feel", feel)) continue;
        if (feel.FindInt32("result", &value) == B_OK) kind = value;
        else if (feel.FindUInt32("result", &kind) != B_OK) continue;
        if (kind != B_NORMAL_WINDOW_FEEL) continue;
        if (get("Hidden", hidden)) hidden.FindBool("result", &isHidden);
        if (get("Minimize", mini)) mini.FindBool("result", &isMinimized);
        if (isHidden && !isMinimized) continue;
        if (!get("Title", title) || title.FindString("result", &name) != B_OK || name == nullptr
            || strcmp(name, "Tracker status") == 0) continue;
        BMessage quit(B_QUIT_REQUESTED);
        quit.AddSpecifier("Window", i);
        tracker.SendMessage(&quit, static_cast<BHandler*>(nullptr), 500000);
    }
    return 0;
}

class TaskbarView : public BufferedView {
public:
    explicit TaskbarView(BRect frame) : BufferedView(frame, "qnx_taskbar") {}
    ~TaskbarView() override { delete fTickRunner; }

    void AttachedToWindow() override {
        Window()->SetPulseRate(500000);
        ReadTasks();
        // (often: the eyes follow the pointer, and the title overlays come and go with it)
        BMessage tick(kMsgEyesTick);
        fTickRunner = new BMessageRunner(BMessenger(this), &tick, 60000);
    }

    void Pulse() override {
        std::vector<team_id> teams;
        for (const Task& task : fTasks) teams.push_back(task.team);
        fWidgets.Sample(teams);
        ReadTasks();
        Redraw();
    }

    void Paint(BView* v) override {
        const BRect b = Bounds();
        v->SetHighColor(kPanel);
        v->FillRect(b);
        v->SetHighColor(kEdge);
        v->StrokeLine(BPoint(0, 0), BPoint(b.right, 0));
        v->SetHighColor(kPanelLight);
        v->StrokeLine(BPoint(0, 1), BPoint(b.right, 1));

        // the Launch button
        fLaunch.Set(2, 3, 84, b.bottom - 2);
        Raised(v, fLaunch, fMenuOpen ? kActive : kPanel, fMenuOpen);
        Icon(v, LaunchIcon(), BPoint(6, 5), 20.0f);
        Text(v, "Launch", 31, 18, 51, kText, kPanel, false, 12.0f);

        // the clock and the tray, from the right
        time_t now = time(nullptr);
        struct tm when;
        localtime_r(&now, &when);
        char clock[64];
        strftime(clock, sizeof(clock), "%a-%d %I:%M%p", &when);
        BFont font(be_plain_font);
        font.SetSize(11.0f);
        const float clockWidth = std::ceil(font.StringWidth(clock)) + 14;
        fClock.Set(b.right - clockWidth, 3, b.right - 2, b.bottom - 2);
        Raised(v, fClock, kPanel, true);
        Text(v, clock, fClock.left + 6, 18, clockWidth, kText, kPanel);
        float trayRight = PaintTray(v, fClock.left - 4);
        if (fWidgets.Width(20) > 0)
            trayRight = fWidgets.Paint(v, this, trayRight - 2, b.bottom + 1, 20.0f);

        // a button for each program
        const float from = fLaunch.right + 6, room = trayRight - 6 - from;
        const float width = fTasks.empty() ? 0 : std::floor(std::min(150.0f, room / fTasks.size()));
        for (size_t i = 0; i < fTasks.size(); ++i) {
            const Task& task = fTasks[i];
            const BRect button(from + i * width, 3, from + (i + 1) * width - 3, b.bottom - 2);
            const rgb_color face = task.active ? kPressed : kTaskWell;
            const rgb_color label = task.active ? rgb_color{ 255, 255, 255, 255 } : kText;
            Sunken(v, button, face);
            if (width >= 24) {
                Icon(v, task.icon, BPoint(button.left + 5, 6));
                fWidgets.PaintLoad(v, BRect(button.left + 5, 6, button.left + 20, 21), task.team);
            }
            if (width >= 50)
                Text(v, task.name.c_str(), button.left + 27, 18, button.Width() - 31, label, face);
        }
        fTaskFrom = from;
        fTaskWidth = width;
    }

    void MouseDown(BPoint where) override {
        int32 buttons = 0;
        if (Window()->CurrentMessage() != nullptr) Window()->CurrentMessage()->FindInt32("buttons", &buttons);
        const BPoint screen = ConvertToScreen(where);
        DismissTitles();
        if (fWidgets.Click(this, where, buttons)) return;
        if (fLaunch.Contains(where)) {
            OpenLaunchMenu();
            return;
        }
        if (fClock.Contains(where)) {      // the Deskbar clock's calendar and menu
            Forward(kDeskbarClockItemId, buttons, ConvertToScreen(BPoint(fClock.left + fClock.Width() / 2, 0)), 0);
            return;
        }
        for (const TrayPicture& item : fTray) {
            if (!item.area.Contains(where)) continue;
            Forward(item.id, buttons, screen, 0);
            return;
        }
        if (fTaskWidth > 0 && where.x >= fTaskFrom) {
            const size_t i = static_cast<size_t>((where.x - fTaskFrom) / fTaskWidth);
            if (i >= fTasks.size()) return;
            const Task task = fTasks[i];
            if ((buttons & B_SECONDARY_MOUSE_BUTTON) != 0) {
                MenuEntry close;
                close.label = "Close " + task.name;
                close.command = 'qxcl';
                close.value = task.team;
                close.icon = task.icon;
                OpenMenu(std::vector<MenuEntry>(1, close), screen.x, Window()->Frame().top, BMessenger(this), &fIcons);
            } else if (task.team == FrontmostUserWindowTeam()) {
                do_minimize_team(BRect(), task.team, false);
            } else {
                BringTaskForward(task.team);
            }
        }
    }

    void MessageReceived(BMessage* message) override {
        if (message->what == kMsgEyesTick) {
            BRect area;
            if (fWidgets.Tick(this, area)) RedrawArea(area);
            FollowTitles();
        } else if (message->what == 'qxcl') {
            int32 team = -1;
            if (message->FindInt32("team", &team) != B_OK) return;
            app_info info;
            if (be_roster->GetRunningAppInfo(team, &info) == B_OK && strcmp(info.signature, "application/x-vnd.Be-TRAK") == 0) {
                const thread_id thread = spawn_thread(CloseTrackerWindows, "close tracker windows", B_NORMAL_PRIORITY, nullptr);
                if (thread >= 0) resume_thread(thread);
            } else {
                BMessenger(nullptr, team).SendMessage(B_QUIT_REQUESTED);
            }
        } else if (message->what == 'qxcf') {
            OpenSettingsWindow();
        } else if (message->what == 'qxrb' || message->what == 'qxsd') {
            AskToShutDown(message->what == 'qxrb');
#ifdef HD_VITRUVIAN
        } else if (message->what == 'qxlk') {
            HdLockScreen();
        } else if (message->what == 'qxlo') {
            HdLogOut();
        } else if (message->what == 'qxsp') {
            HdSuspend();
#endif
        } else if (message->what == B_MOUSE_WHEEL_CHANGED) {
            float turn = 0;
            BPoint where;
            uint32 buttons = 0;
            GetMouse(&where, &buttons, false);
            if (message->FindFloat("be:wheel_delta_y", &turn) != B_OK || turn == 0) return;
            for (const TrayPicture& item : fTray)
                if (item.area.Contains(where)) Forward(item.id, 0, ConvertToScreen(where), turn < 0 ? 1 : -1);
        } else {
            BView::MessageReceived(message);
        }
    }

protected:
    // A program's windows to the front, the minimized ones of this workspace taken up again one by one (bringing the team
    // forward alone leaves Tracker's where they are).
    static void BringTaskForward(team_id team) {
        const int32 workspace = current_workspace();
        int32 count = 0;
        int32* tokens = get_token_list(team, &count);
        for (int32 i = 0; tokens != nullptr && i < count; ++i) {
            client_window_info* window = get_window_info(tokens[i]);
            if (window == nullptr) continue;
            const bool minimized = window->is_mini && window->feel == B_NORMAL_WINDOW_FEEL
                && (window->workspaces & (1 << workspace)) != 0;
            const int32 token = window->server_token;
            free(window);
            if (minimized) do_window_action(token, B_BRING_TO_FRONT, BRect(), false);
        }
        free(tokens);
        be_roster->ActivateApp(team);
        do_bring_to_front_team(BRect(), team, false);
    }

    struct Click { int32 id, buttons, wheel; BPoint at; };

    static void Forward(int32 id, int32 buttons, BPoint at, int32 wheel) {
        Click* click = new Click{ id, buttons, wheel, at };
        const thread_id thread = spawn_thread([](void* data) -> int32 {
            Click* c = static_cast<Click*>(data);
            ForwardClickToTrayItem(c->id, c->buttons, c->at.x, c->at.y, c->wheel);
            if (c->id == kDeskbarClockItemId && c->buttons != 0)
                BringClockCalendar(c->at.x, c->at.y - 8.0f, c->buttons == 1 ? 2000000 : 20000000);
            delete c;
            return 0;
        }, "qnx tray click", B_NORMAL_PRIORITY, click);
        if (thread < 0 || resume_thread(thread) != B_OK) delete click;
    }

    // The pictures of the Deskbar's tray items (the ones the dock shows too); returns where they start.
    float PaintTray(BView* v, float right) {
        fTray.clear();
        std::vector<std::pair<int32, std::string> > items = AllDeskbarItems();
        std::vector<std::pair<TrayPicture, LiveTrayPicture> > shown;
        float total = 0;
        {
            BAutolock locked(gLiveTrayLock);
            for (const auto& item : items) {
                if (TrayItemIsLeftOut(item.second) || IsEyesItem(item.second)) continue;
                const auto found = gLiveTrayPictures.find(item.second);
                if (found == gLiveTrayPictures.end() || found->second.height <= 0) continue;
                TrayPicture picture{ item.first, item.second, BRect() };
                total += std::floor(16.0f * found->second.width / found->second.height) + 5;
                shown.push_back(std::make_pair(picture, found->second));
            }
        }
        if (shown.empty()) return right;
        const float left = right - total - 7;
        TrayGround(v, BRect(left, 3, right, Bounds().bottom - 2));
        const float top = std::floor((Bounds().Height() - 15) / 2);
        float x = left + 5;
        for (auto& item : shown) {
            const LiveTrayPicture& p = item.second;
            const float width = std::floor(16.0f * p.width / p.height);
            BBitmap bitmap(BRect(0, 0, p.width - 1, p.height - 1), B_RGBA32);
            for (int32 row = 0; row < p.height; ++row)
                memcpy(static_cast<uint8*>(bitmap.Bits()) + row * bitmap.BytesPerRow(), p.pixels.data() + row * p.width,
                    p.width * 4);
            TrayColours(bitmap);
            item.first.area.Set(x, top, x + width - 1, top + 15);
            v->SetDrawingMode(B_OP_ALPHA);
            v->SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
            v->DrawBitmap(&bitmap, bitmap.Bounds(), item.first.area, B_FILTER_BITMAP_BILINEAR);
            v->SetDrawingMode(B_OP_COPY);
            fTray.push_back(item.first);
            x += width + 5;
        }
        return left;
    }

    // The program whose button is at a point, and the button; -1: none.
    virtual team_id TaskAt(BPoint where, BRect& button) {
        if (fTaskWidth <= 0 || where.x < fTaskFrom || where.y < 0 || where.y > Bounds().bottom) return -1;
        const size_t i = static_cast<size_t>((where.x - fTaskFrom) / fTaskWidth);
        if (i >= fTasks.size()) return -1;
        button.Set(fTaskFrom + i * fTaskWidth, 0, fTaskFrom + (i + 1) * fTaskWidth - 3, Bounds().bottom);
        return fTasks[i].team;
    }

    // The overlay goes away, and does not come back until the pointer has left the button.
    void DismissTitles() {
        CloseTitleList();
        fTitleShown = -1;
        BPoint where;
        uint32 held = 0;
        GetMouse(&where, &held, false);
        BRect button;
        fTitleSpent = TaskAt(where, button);
    }

    // Resting on a program's button shows its windows' titles over it; they stay while the pointer is on the button or on
    // them, and go a moment after it has left both.
    void FollowTitles() {
        BPoint where;
        uint32 held = 0;
        GetMouse(&where, &held, false);
        const BPoint screen = ConvertToScreen(where);
        BRect button;
        const team_id over = WidgetOn(kWidgetTitles) ? TaskAt(where, button) : -1;
        const bigtime_t now = system_time();
        if (over != fTitleSpent) fTitleSpent = -1;
        if (fTitleShown >= 0 && !gTitleList.IsValid()) fTitleShown = -1;      // (a title was picked)
        if (fTitleShown >= 0) {
            const bool there = over == fTitleShown || fTitleFrame.InsetByCopy(-2, -4).Contains(screen);
            if (there) fTitleAway = now;
            else if (over >= 0 || now - fTitleAway > 300000 || !WidgetOn(kWidgetTitles)) {
                CloseTitleList();
                fTitleShown = -1;
            }
            if (there) return;
        }
        if (over < 0 || over == fTitleSpent || held != 0 || gOpenMenu.IsValid()) {
            fTitleOver = -1;
            return;
        }
        if (over != fTitleOver) {
            fTitleOver = over;
            fTitleSince = now;
            return;
        }
        if (fTitleShown == over || now - fTitleSince < 350000) return;
        const std::vector<TitleRow> rows = WindowsOf(over);
        if (rows.empty()) return;
        const BBitmap* icon = nullptr;
        for (const Task& task : fTasks)
            if (task.team == over) icon = task.icon;
        BFont font(be_plain_font);
        font.SetSize(11.0f);
        float wide = 150.0f;
        for (const TitleRow& row : rows) wide = std::max(wide, std::ceil(font.StringWidth(row.title.c_str())) + 46);
        wide = std::min(wide, 360.0f);
        const BRect display = PrimaryFrame();
        const BRect bar = Window()->Frame();
        const float high = std::min(rows.size() * kTitleRow + 6, bar.top - display.top - 8);
        float left = std::floor(ConvertToScreen(BPoint((button.left + button.right) / 2, 0)).x - wide / 2);
        left = std::max(display.left + 2, std::min(left, display.right - wide - 2));
        fTitleFrame.Set(left, bar.top - high - 4, left + wide - 1, bar.top - 5);
        BWindow* window = MenuRoot::NewWindow(fTitleFrame);
        window->SetTitle(SHELL_NAME " titles");
        window->AddChild(new TitleListView(fTitleFrame.OffsetToCopy(B_ORIGIN), rows, icon));
        gTitleList = BMessenger(window);
        window->Show();
        fTitleShown = over;
        fTitleAway = now;
    }

    ShellWidgets fWidgets;
    BMessageRunner* fTickRunner = nullptr;
    team_id fTitleOver = -1, fTitleShown = -1, fTitleSpent = -1;
    bigtime_t fTitleSince = 0, fTitleAway = 0;
    BRect fTitleFrame;

    virtual void TrayGround(BView* v, BRect area) { Raised(v, area, kTrayGround, true); }
    virtual void TrayColours(BBitmap&) {}      // (a style may change a tray item's picture to suit its ground)

    const BBitmap* LaunchIcon() {
        if (fLaunchIcon == nullptr) {
            fLaunchIcon = BitmapFromIconData(std::vector<uint8>(kQnxLaunchIcon, kQnxLaunchIcon + sizeof(kQnxLaunchIcon)), 20);
        }
        return fLaunchIcon;
    }

    void ReadTasks() {
        std::vector<Task> tasks;
        BList teams;
        be_roster->GetAppList(&teams);
        // (the program whose window is on top, not the active one: Tracker stays active with all its windows minimized,
        // as the Desktop is its own)
        const team_id front = FrontmostUserWindowTeam();
        for (int32 i = 0; i < teams.CountItems(); ++i) {
            const team_id team = static_cast<team_id>(reinterpret_cast<addr_t>(teams.ItemAt(i)));
            app_info info;
            if (team == be_app->Team() || be_roster->GetRunningAppInfo(team, &info) != B_OK
                || (info.flags & B_BACKGROUND_APP) != 0 || strcmp(info.signature, "application/x-vnd.Be-TSKB") == 0
                || !TeamHasUserWindow(team)) continue;
            BPath path(&info.ref);
            if (path.InitCheck() != B_OK) continue;
            Task task;
            task.team = team;
            task.name = info.ref.name;
            task.active = team == front;
            std::string key = std::string("sig:") + info.signature, wineIcon;
            DockedApp windows;
            if (IsWineSignature(info.signature)) {
                BPath saved;
                if (find_directory(B_USER_CACHE_DIRECTORY, &saved) == B_OK) {
                    BString file;
                    file.SetToFormat("%s/wine-icons/%d.wicn", saved.Path(), static_cast<int>(team));
                    if (BEntry(file.String()).Exists()) wineIcon = file.String();
                }
                if (ReadWineLaunch(team, windows)) {
                    key = windows.Key();
                    task.name = windows.name;
                } else {
                    key.clear();
                    int32 count = 0;
                    int32* tokens = get_token_list(team, &count);
                    for (int32 w = 0; tokens != nullptr && w < count; ++w) {
                        client_window_info* window = get_window_info(tokens[w]);
                        if (window == nullptr) continue;
                        const bool named = window->feel == B_NORMAL_WINDOW_FEEL && window->name[0] != '\0'
                            && window->show_hide_level <= 0;
                        if (named) task.name = window->name;
                        free(window);
                        if (named) break;
                    }
                    free(tokens);
                }
            }
            task.icon = fIcons.OfApp(key, path.Path(), wineIcon);
            task.key = key;
            tasks.push_back(task);
        }
        fTasks.swap(tasks);
    }

    // The system's own shutdown, which asks first: a menu entry is easily hit by mistake. (Started without forking this
    // program, which draws with OpenGL.)
    static void AskToShutDown(bool reboot) {
#ifdef HD_VITRUVIAN
        HdShutDown(reboot, true);
        return;
#endif
        const char* arguments[] = { HdPath("/boot/system/bin/shutdown"), "-a", reboot ? "-r" : nullptr, nullptr };
        const thread_id thread = load_image(reboot ? 3 : 2, arguments, const_cast<const char**>(environ));
        if (thread >= 0) resume_thread(thread);
    }

    // The Launch menu: the Deskbar menu's folders, the settings, and Reboot and Shutdown.
    virtual void OpenLaunchMenu() {
        // (the click that has just closed the menu does not open it again)
        if (system_time() - gMenuClosed < 250000) return;
        std::vector<MenuEntry> entries;
        const struct { const char* folder; const char* title; } kinds[] = { { "Applications", "Applications" },
            { "Demos", "Demos" }, { "Desktop applets", "Desktop applets" }, { "Preferences", "Configure" } };
        for (const auto& kind : kinds) {
            MenuEntry entry;
            entry.folder = std::string(HdPath("/boot/system/data/deskbar/menu/")) + kind.folder;
            if (!BEntry(entry.folder.c_str()).Exists()) continue;
            entry.label = kind.title;
            entry.icon = fIcons.OfFile(entry.folder);
            entries.push_back(entry);
        }
        MenuEntry line;
        line.separator = true;
        entries.push_back(line);
        MenuEntry about;
        about.label = "About this system";
        about.program = HdPath("/boot/system/apps/AboutSystem");
        about.icon = fIcons.OfFile(about.program);
        entries.push_back(about);
        MenuEntry settings;
        settings.label = SHELL_NAME " settings" B_UTF8_ELLIPSIS;
        settings.command = 'qxcf';
        settings.icon = LaunchIcon();
        entries.push_back(settings);
        entries.push_back(line);
#ifdef HD_VITRUVIAN
        const struct { const char* label; uint32 command; } session[] = { { "Lock screen", 'qxlk' }, { "Log out", 'qxlo' },
            { "Suspend", 'qxsp' } };
        for (const auto& one : session) {
            if (one.command == 'qxsp' && !HdCanSuspend()) continue;
            MenuEntry entry;
            entry.label = one.label;
            entry.command = one.command;
            entries.push_back(entry);
        }
#endif
        MenuEntry reboot;
        reboot.label = "Reboot";
        reboot.command = 'qxrb';
        entries.push_back(reboot);
        MenuEntry shutdown;
        shutdown.label = "Shutdown";
        shutdown.command = 'qxsd';
        entries.push_back(shutdown);
        const BRect bar = Window()->Frame();
        OpenMenu(entries, bar.left + fLaunch.left, bar.top, BMessenger(this), &fIcons);
    }

    IconStore fIcons;
    std::vector<Task> fTasks;
    std::vector<TrayPicture> fTray;
    BBitmap* fLaunchIcon = nullptr;
    BRect fLaunch, fClock;
    float fTaskFrom = 0, fTaskWidth = 0;
    bool fMenuOpen = false;
};

static bool gEdgeWindowsMayQuit = false;

// Whether a window of another program that fills the screen is the one in front on this workspace (a program in full screen, a
// game). The windows are looked at front to back: such a one before any ordinary window means yes. Floating windows, menus and
// the Desktop (a feel of 1024 and up) do not count, nor does anything of this program or of the Deskbar (its window is an
// ordinary one and may lie in front, hidden in its corner or not).
static bool FullScreenWindowInFront() {
    const BRect screen = PrimaryFrame();
    const int32 workspace = current_workspace();
    int32* tokens = nullptr;
    int32 count = 0;
    if (BPrivate::get_window_order(workspace, &tokens, &count) != B_OK || tokens == nullptr)
        return false;
    const team_id own = be_app != nullptr ? be_app->Team() : -1;
    const team_id deskbar = be_roster != nullptr ? be_roster->TeamFor("application/x-vnd.Be-TSKB") : -1;
    bool full = false, decided = false;
    for (int32 i = 0; i < count && !decided; ++i) {      // (the front one first)
        client_window_info* info = get_window_info(tokens[i]);
        if (info == nullptr) continue;
        const bool counts = info->team != own && info->team != deskbar && !info->is_mini && info->show_hide_level <= 0
            && (info->workspaces & (1 << workspace)) != 0
            && (info->feel == B_NORMAL_WINDOW_FEEL || info->feel == B_MODAL_APP_WINDOW_FEEL
                || info->feel == B_MODAL_ALL_WINDOW_FEEL);
        if (counts) {
            full = info->window_left <= screen.left && info->window_top <= screen.top
                && info->window_right >= screen.right && info->window_bottom >= screen.bottom;
            decided = full || info->feel == B_NORMAL_WINDOW_FEEL;
        }
        free(info);
    }
    free(tokens);
    return full;
}

static const uint32 kMsgLookForFullScreen = 'qFsc';

// A bar of a theme, along an edge of the screen and in front of the windows; out of the way while a window fills the screen.
class EdgeWindow : public BWindow {
public:
    EdgeWindow(BRect frame, const char* title)
        : BWindow(frame, title, B_NO_BORDER_WINDOW_LOOK, B_FLOATING_ALL_WINDOW_FEEL,
            B_NOT_MOVABLE | B_NOT_RESIZABLE | B_NOT_ZOOMABLE | B_NOT_CLOSABLE | B_NOT_MINIMIZABLE | B_AVOID_FOCUS
            | B_WILL_ACCEPT_FIRST_CLICK, B_ALL_WORKSPACES) {
        BMessage look(kMsgLookForFullScreen);
        fWatch = new BMessageRunner(BMessenger(this), &look, 250000);
    }
    ~EdgeWindow() override { delete fWatch; }
    void MessageReceived(BMessage* message) override {
        if (message->what != kMsgLookForFullScreen) {
            BWindow::MessageReceived(message);
            return;
        }
        const bool away = FullScreenWindowInFront();
        if (away != fAway) {
            fAway = away;
            if (away) Hide();
            else Show();
        }
    }
    // (never closed by a click or a quit of its program: its owner ends it, or, when the program itself is ending and could
    // not wait for the window, sets gEdgeWindowsMayQuit and sends it B_QUIT_REQUESTED)
    bool QuitRequested() override { return gEdgeWindowsMayQuit; }
private:
    BMessageRunner* fWatch = nullptr;
    bool fAway = false;
};

static EdgeWindow* gShelf = nullptr;
static EdgeWindow* gTaskbar = nullptr;

static BView* NewXpTaskbar(BRect frame);      // (xp_theme.h)
static void CloseXpStartMenu();
static BView* NewElevenTaskbar(BRect frame);  // (eleven_theme.h)
static BView* NewOceanTaskbar(BRect frame);   // (ocean_theme.h)
static void CloseElevenStartMenu();

} // namespace qnx

// (the Deskbar takes SetAutoHide() as "switch", whatever is asked for: only asked when it is the other way)
static void QnxSetDeskbarAutoHide(BDeskbar& deskbar, bool hide) {
    if (deskbar.IsAutoHide() != hide) deskbar.SetAutoHide(hide);
}

// "Hide the Deskbar": it goes to the top left corner and hides; how it was is kept (in the settings too, for a start after
// hDesktop went away without putting it back) and given back when the choice is off, and when hDesktop quits.
static bool QnxMoveDeskbarAway() {
#ifdef SHELL_HOST_HIDES_DESKBAR
    return ShellHostHideDeskbar(true);
#endif
    BDeskbar deskbar;
    if (!deskbar.IsRunning()) return false;
    if (gQnxDeskbar.location < 0) {
        bool expanded = false;
        gQnxDeskbar.location = deskbar.Location(&expanded);
        gQnxDeskbar.expanded = expanded;
        gQnxDeskbar.autoHide = deskbar.IsAutoHide();
        SaveConfiguration();
    }
    deskbar.SetLocation(B_DESKBAR_LEFT_TOP, false);
    QnxSetDeskbarAutoHide(deskbar, true);
    return true;
}

static void QnxPutDeskbarBack() {
#ifdef SHELL_HOST_HIDES_DESKBAR
    if (gQnxDeskbar.location < 0) {
        ShellHostHideDeskbar(false);
        return;
    }
    // (a Deskbar that an older run moved to the corner is put back the old way, below)
#endif
    if (gQnxDeskbar.location < 0) return;
    BDeskbar deskbar;
    if (!deskbar.IsRunning()) return;
    // (somewhere else first: set to the place it is already at, it would stay off the screen)
    if (deskbar.Location() == static_cast<deskbar_location>(gQnxDeskbar.location)) deskbar.SetLocation(B_DESKBAR_TOP, false);
    deskbar.SetLocation(static_cast<deskbar_location>(gQnxDeskbar.location), gQnxDeskbar.expanded);
    QnxSetDeskbarAutoHide(deskbar, gQnxDeskbar.autoHide);
    gQnxDeskbar.location = -1;
    SaveConfiguration();
}

// Called all the time by the main loop: does what the shown theme's choice asks for.
static bool gQnxDeskbarHidden = false;      // (the host sets it false when it shows the Deskbar itself)
static void UpdateDeskbarHiding() {
    bool& hidden = gQnxDeskbarHidden;
    static bigtime_t last = 0;
    const bool wanted = gHideDeskbar[gTheme];
    const bool change = wanted ? !hidden : hidden || gQnxDeskbar.location >= 0;
    if ((!change && !hidden) || system_time() - last < 250000) return;   // (often: it comes back when a program starts)
    last = system_time();
    if (!change) QnxKeepDeskbarOutOfSight();
    else if (wanted) hidden = QnxMoveDeskbarAway();
    else {
        QnxPutDeskbarBack();      // (also one left hidden by a run that ended without putting it back)
        hidden = false;
    }
}

// A theme with a desktop of its own: QNX's shelf and taskbar, or the taskbar of the XP or the 11 style.
static void QnxThemeStart() {
    if (qnx::gTaskbar != nullptr) return;
    const bool xp = IsXpTheme(gTheme), eleven = IsElevenTheme(gTheme);
    qnx::SetPalette(gTheme == kThemeQnxDark || gTheme == kThemeXpDark || gTheme == kThemeElevenDark, xp, eleven);
    const bool ocean = IsOceanTheme(gTheme);
    if (ocean) {      // its menus: the colours of shallow water
        qnx::kPanel = { 224, 242, 248, 255 };
        qnx::kPanelLight = { 255, 255, 255, 255 };
        qnx::kPanelDark = { 150, 192, 206, 255 };
        qnx::kEdge = { 14, 78, 104, 255 };
        qnx::kText = { 4, 42, 64, 255 };
        qnx::kSelect = { 148, 212, 236, 255 };
    }
    qnx::kBarHeight = xp ? kXpBarHeight : eleven ? kElevenBarHeight : ocean ? kOceanBarHeight : kQnxBarHeight;
    const BRect screen = PrimaryFrame();
    const BRect bar(screen.left, screen.bottom - qnx::kBarHeight + 1, screen.right, screen.bottom);
    if (IsQnxTheme(gTheme)) {
        const BRect shelf(screen.right - qnx::kShelfWidth + 1, screen.top, screen.right, screen.bottom - qnx::kBarHeight);
        qnx::gShelf = new qnx::EdgeWindow(shelf, SHELL_NAME " shelf");
        qnx::gShelf->AddChild(new qnx::ShelfView(shelf.OffsetToCopy(B_ORIGIN)));
        qnx::gShelf->AddCommonFilter(new BMessageFilter('tgDb', qnx::ThemeWorkspacesRemoveFilter));
        qnx::gShelf->Show();
    }
    qnx::gTaskbar = new qnx::EdgeWindow(bar, SHELL_NAME " taskbar");
    if (xp) qnx::gTaskbar->AddChild(qnx::NewXpTaskbar(bar.OffsetToCopy(B_ORIGIN)));
    else if (eleven) qnx::gTaskbar->AddChild(qnx::NewElevenTaskbar(bar.OffsetToCopy(B_ORIGIN)));
    else if (ocean) qnx::gTaskbar->AddChild(qnx::NewOceanTaskbar(bar.OffsetToCopy(B_ORIGIN)));
    else qnx::gTaskbar->AddChild(new qnx::TaskbarView(bar.OffsetToCopy(B_ORIGIN)));
    qnx::gTaskbar->AddCommonFilter(new BMessageFilter('tgDb', qnx::ThemeWorkspacesRemoveFilter));
    qnx::gTaskbar->Show();
}

static void QnxThemeStop() {
    qnx::CloseXpStartMenu();
    qnx::CloseElevenStartMenu();
    qnx::CloseTitleList();
    qnx::CloseMenu();
    snooze(50000);     // (it uses the taskbar's icons)
    for (qnx::EdgeWindow** window : { &qnx::gShelf, &qnx::gTaskbar }) {
        if (*window != nullptr && (*window)->Lock()) (*window)->Quit();
        *window = nullptr;
    }
}

#endif // HDESKTOP_QNX_THEME_H
