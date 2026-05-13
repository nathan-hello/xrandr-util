# xrandr-util

`xrandr-util` is a small dwm-friendly XRandR utility/daemon that replaces the parts of `autorandr` you do not want.

It should:

- Detect monitor connection changes under X11 using XRandR.
- When an external monitor disconnects, explicitly disable it with XRandR `--off` semantics so dwm moves windows back to active outputs.
- When an external monitor connects, automatically enable it at the highest resolution and highest refresh rate available for that resolution.
- Prefer a simple laptop-centric layout where `eDP` is the internal display and external outputs can be placed relative to it.
- Provide manual commands:
  - `current`: show concise output/display state and placement.
  - `off`: turn off all connected non-`eDP` displays.
  - `refresh`: turn external monitors off and back on.
  - `move OUTPUT left|right [REF_OUTPUT]`: move a connected external output left or right of a reference output, defaulting the reference to `eDP`.
  - `daemon`: run continuously and react to monitor hotplug events.
- Save current display state to:

```text
$XDG_DATA_HOME/xrandr-watch/state.csv
```

or fallback:

```text
~/.local/share/xrandr-watch/state.csv
```

## X11 / XRandR rules

- Use `libX11` and `libXrandr` for the core logic.
- Do not shell out to `xrandr` for display management.
- Treat `eDP` as exempt from all mutating commands.
- `current` is read-only and may show `eDP`.
- `move` may use `eDP` as the default reference, but must not mutate it.
- `off` must disable all connected non-`eDP` outputs.
- `refresh` must only cycle non-`eDP` outputs off and back on.
- The daemon must react to hotplug events and manage only external outputs.

## Important implementation lessons

- `xrandr --right-of` / `--left-of` are CLI sugar, not special C APIs.
- The real C primitive is `XRRSetCrtcConfig()`.
- For `move`, keep the target output’s current mode, rotation, and outputs, and only change its x/y position.
- Do not “help” a working move path with extra off/on cycles, primary-output changes, or screen-size nudges unless there is a proven need.
- Negative-root layout experiments can confuse dwm; prefer the minimal working CRTC reconfigure path.
- Keep the daemon loop simple: select RandR input, snapshot outputs, reconcile hotplug transitions, and avoid touching `eDP`.
- Prefer small, explicit helpers over repeated ad hoc checks.
- Keep stdout minimal and scriptable.
