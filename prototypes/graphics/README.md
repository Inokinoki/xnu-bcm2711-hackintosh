# Graphics prototypes (work in progress, not part of any build)

Drivers written to get Apple's `WindowServer` (macOS 13.5) running on this kernel.
They are compiled outside the tree and loaded into a running test kernel; the plan is
to turn them into patches under `xnu/patches-8796.141.3/`.

| File | What it provides |
|---|---|
| `hid.cpp` | `IOHIDSystem`: event memory and the default mouse/keyboard parameters (no input devices yet) |
| `surf.cpp`, `surf.h` | `IOSurfaceRoot`: shared pixel buffers |
| `fb.cpp` | `IOMobileFramebuffer`: shows a surface on the firmware framebuffer, vsync notices |
| `sbx.cpp` | "Sandbox" and "Quarantine" policies for a system where nothing is sandboxed |

Also needed, so far only applied to the test kernel or to memory:

- `mac_vnode_check_signature` marks parsed signatures `CS_SIGNED`; without it `csops()` returns no entitlements.
  Nothing verifies who signed a program, so any program can claim any entitlement.
- `priv_check_cred` allows everything.
- One instruction of SkyLight, in memory: `WSSystemCanCompositeWithMetal` aborts without a GPU; it is made to
  go on with SkyLight's own software compositor.
- `defaults write /Library/Preferences/.GlobalPreferences CAEnableIOSurfaceCompression -bool NO`
  (also `CAEnableFramebufferCompression`).
- A device tree node `arm-io/disp0` with `device_type` = `display-subsystem`.
