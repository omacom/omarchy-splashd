# omarchy-splashd

Native DRM/KMS boot splash and LUKS unlock prompt daemon for Omarchy.

Renders the themed boot screen, centered five-band Omarchy wordmark, and password unlock prompt directly into dumb DRM framebuffers with FreeType2, `libinput`, and `libxkbcommon`—without needing Sway, Wayland, Qt, Mesa, or seatd in the initramfs.

Supports multi-GPU outputs, HiDPI scaling, keyboard layout switching, password reveal toggle, relative and absolute pointer/touch input, live DRM hot-swap when a native GPU replaces `simpledrm`, and flicker-free `DRM_IOCTL_MODE_CLOSEFB` graphical handoff into Hyprland.

Panels mounted rotated (for example a portrait tablet panel that reports `panel orientation`) are composed at the logical size and turned into the panel's native scanout orientation on the CPU, so the splash and unlock prompt stay upright without any Hyprland or compositor involvement. Set `OMARCHY_SPLASH_ROTATION=cw|ccw|180|normal` to override the orientation detected from the connector, and pass `--rotate cw|ccw|180` to `--render-preview` to check the rotated frame offscreen. `--print-rotation` prints the connected outputs that need one as `NAME<TAB>TRANSFORM`, for a compositor that does not apply the panel orientation itself.

Build with `make` (needs `libdrm`, `freetype2`, `libinput`, `libxkbcommon`, `libudev`, `pkgconf`, and a C compiler) and install with `make install` (installs to `/usr/lib/omarchy-splash/omarchy-splashd`).
