# xrandr-util Requirements

- This is a small, dwm-friendly XRandR utility/daemon written in C.
- Use `libX11` and `libXrandr` for the core logic.
- Treat `eDP` as exempt from all mutating commands.
- The only exception is that `move` may use `eDP` as the default reference
  axis.
- `off` must disable all connected non-`eDP` outputs.
- `refresh` must only cycle non-`eDP` outputs off and back on.
- The daemon must react to hotplug events and manage only external outputs.
- Connected external outputs should be enabled at the highest resolution and
  highest refresh rate available for that resolution.
- `current` is read-only and may show `eDP`.
- `move OUTPUT left|right [REF_OUTPUT]` should position `OUTPUT` relative to
  `REF_OUTPUT`, defaulting to `eDP` when the reference is omitted.
- Keep stdout minimal and scriptable.
- Save state to `$XDG_DATA_HOME/xrandr-watch/state.csv` or
  `~/.local/share/xrandr-watch/state.csv`.
