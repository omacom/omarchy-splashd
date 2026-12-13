# omarchy-splashd

Native DRM/KMS boot splash and LUKS unlock prompt daemon for Omarchy.

Renders the themed boot screen, centered five-band Omarchy wordmark, and password unlock prompt directly into dumb DRM framebuffers with FreeType2, `libinput`, and `libxkbcommon`—without needing Sway, Wayland, Qt, Mesa, or seatd in the initramfs.

Supports multi-GPU outputs, HiDPI scaling, keyboard layout switching, password reveal toggle, relative and absolute pointer/touch input, opt-in idle poweroff via `omarchy.splash.timeout=<N>` (or `OMARCHY_SPLASH_TIMEOUT`), live DRM hot-swap when a native GPU replaces `simpledrm`, and flicker-free `DRM_IOCTL_MODE_CLOSEFB` graphical handoff into Hyprland.

Build with `make` (needs `libdrm`, `freetype2`, `libinput`, `libxkbcommon`, `libudev`, `pkgconf`, and a C compiler) and install with `make install` (installs to `/usr/lib/omarchy-splash/omarchy-splashd`).
