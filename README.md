# omarchy-splashd

Native DRM/KMS boot splash and LUKS unlock prompt daemon for Omarchy.

Renders the themed boot screen, centered five-band Omarchy wordmark, and password unlock prompt on the CPU with FreeType2. Displays, modesets, and input go through aquamarine, the backend Hyprland uses, which scans the frames out of dumb buffers—without needing Sway, Wayland, Qt, a Mesa driver, or seatd in the initramfs.

From the password's submission until the desktop takes over, the wordmark's five bars roll down over it. They settle before the handoff, so the last frame is the wordmark at rest, as the desktop's startup cover draws it. `--render-preview --phase progress --roll <ms>` renders a frame of it.

A theme's picture takes the wordmark's place when `/run/omarchy-splash/picture` holds one, up to 512 KiB: either a 16-color pixel-art grid (width and height as two big-endian bytes each, 16 RGB colors, and a byte per pixel, up to 320 by 200, enlarged in whole steps) or an opaque RGB QOI image (up to 1920 by 1200, fitted smoothly into the 960 by 600 logical box). More of the same kind and size right after it, up to 16 and 8 megapixels (8 × 1024 × 1024 pixels) in all, are its next frames, which play in a loop where the bars roll, seven a second, and settle on the first. A single one stays still. Anything malformed or out of bounds leaves the wordmark. `--render-preview --picture <file>` draws one, and `--roll <ms>` the frame showing then.

Supports multi-GPU outputs, HiDPI scaling, keyboard layout switching, password reveal toggle, relative and absolute pointer/touch input, live DRM hot-swap when a native GPU replaces `simpledrm`, and flicker-free `DRM_IOCTL_MODE_CLOSEFB` graphical handoff into Hyprland. The first frame shows before input devices open, and redraws cover only what changed.

Build with `make` and install with `make install` (installs to `/usr/lib/omarchy-splash/omarchy-splashd`). It needs a C compiler, a C++23 compiler, `pkgconf`, `libdrm`, `freetype2`, `libinput`, `libxkbcommon`, `pixman`, `hyprutils`, and Omarchy's `aquamarine` (0.16.0-2.3 or later), which carries the boot splash's additions: `SBackendOptionsV2` with dumb buffers and deferred input, `CBackend::handoff()`, `CBackend::startInput()`, and explicit GPU selection on hot-add.
