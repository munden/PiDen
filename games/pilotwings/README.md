# Pilotwings 64

A native program for the Pi Zero 2 W: the community decompilation compiled natively, hosted by the Birdman64
runtime, with PiDen's own OpenGL ES 2.0 renderer, SDL2 and the PiDen bridge. The sources and the full notes are in
`ports/pilotwings/` (read `ports/pilotwings/README.md`).

- **ROM:** the US version, SHA-1 `ec771aedf54ee1b214c25404fb4ec51cfd43191a` (the hash the decompilation and Birdman64
  name). It is needed to build and at every start.
- **Build (on an x86_64 PC):** `tools/pc-build.sh pilotwings /path/to/rom.z64` makes a package; install it from the
  web page's Files tab or with `pidenctl install`. The program contains compiled game code, so the package is for your
  own use and must not be shared.
- **Picture size:** 426x240 until you choose another. Widescreen is automatic on a 16:9 size.
- **Modifications:** 30 frames a second, fill the screen, original 4:3, far view (`mods.ini`).
- **State:** on a PC with a strict OpenGL ES 2.0 context it plays from the title through the menus into a flight.
  The Pi program starts under emulation. Nothing has run on a real Pi: frame rate, sound and controllers there are
  unknown. There is no shadow under the aircraft, and sound has not been listened to.
