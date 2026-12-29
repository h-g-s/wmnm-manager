# wmnm-manager

A NetworkManager dockapp for Window Maker, drawn with WINGs.

* The tile shows the current connection: wired, or the Wi-Fi network name with
  its signal strength.
* Click it to list the other connections, strongest signal first. The list opens
  on whichever side of the dock app is visible.
* Passwords are asked for when needed and stored in the Secret Service
  (for example gnome-keyring).
* Text uses the WINGs system fonts (`SystemFont` and `BoldSystemFont` in
  `~/GNUstep/Defaults/WMGLOBAL`).

## Building

Requirements: WINGs (from Window Maker), and the development files of GLib/GIO,
cairo, libX11, libXext and libXinerama.

    make
    sudo make install

If WINGs is not installed under `/usr/local`, use `make WMPREFIX=/usr`.

## Running

    wmnm-manager [-display DISPLAY] [-s SIZE] [--no-agent]

`-s` sets the tile size in pixels (default 64). `--no-agent` leaves password
prompts to another program.

Drag the tile by its border to the Window Maker dock, then enable "Start when
Window Maker is started" in its settings. `gnome-keyring` should be started
with your session.

This replaces the `nm-applet` tray icon, so you may want to stop starting both:
each one registers as a password agent. Passwords saved by `nm-applet` in the
keyring are reused.

## Limitations

* New 802.1X (enterprise) networks must first be set up with another tool, such
  as `nmtui` or `nm-connection-editor`.
* VPNs are not handled.
* Colour emoji in network names are not drawn.

## Testing

    make check

This runs the dock app against a fake NetworkManager and a real gnome-keyring on
private D-Bus buses and a virtual X server. It needs `Xvfb`, `xdotool`,
`dbus-daemon`, `gnome-keyring-daemon` and Python with `dbus` and `gi`. Set
`SHOTS=dir` to keep screenshots (needs ImageMagick).

## License

GPL-2.0-or-later.
