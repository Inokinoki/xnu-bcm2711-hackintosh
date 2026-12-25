# Graphics prototypes: the macOS login screen

With these, the unmodified macOS 13.5 (22G74) userland shows Apple's own login screen (`logind`, `loginwindow`,
`SecurityAgent`, `WindowServer`) on this kernel in QEMU `raspi4b`. **Work in progress, not part of any build**: the
drivers are compiled outside the tree and loaded into a running test kernel through QEMU's gdb stub. The plan is to
turn them into patches under `xnu/patches-8796.141.3/`. Nothing here has run on a built kernel or on a real Pi.

| File | What it provides |
|---|---|
| `hid.cpp` | `IOHIDSystem`: event memory and the default mouse/keyboard parameters (no input devices yet) |
| `surf.cpp`, `surf.h` | `IOSurfaceRoot`: shared pixel buffers (create, look up, map, lock, ports, values, use counts) |
| `fb.cpp` | `IOMobileFramebuffer`: copies the presented surface to the firmware framebuffer; vsync notices |
| `sbx.cpp`, `sent.cpp` | "Sandbox" and "Quarantine" policies for a system where nothing is sandboxed; `security.mac.sandbox.sentinel` |
| `qemu/dev-qemu.diff` | Development QEMU: LSE/PAC/... executed directly, two snapshot fixes. About 10 times faster |

## Status

The login screen stays up (watched for 12 minutes, same `WindowServer` process) and shows the password field. There is
no keyboard or mouse driver yet, so nobody can log in.

`fb.cpp` copies each presented frame into the buffer it replaces. `WindowServer` alternates between two buffers and
redraws only what changed; without the copy every other frame showed mostly grey. Why the changed areas of the previous
frame are not redrawn or copied by `WindowServer` itself is not known.

## What else was needed

Kernel, so far only patched into the test kernel:

- `mac_vnode_check_signature` marks parsed signatures `CS_SIGNED`; without it `csops()` returns no entitlements.
  **Nothing verifies who signed a program, so any program can claim any entitlement.**
- Processes report `CS_PLATFORM_BINARY`; `SecurityAgent` refuses other callers ("Unapproved caller"). The test kernel
  says so for every process; a patch should look at the platform field of the code directory.
- `priv_check_cred` allows everything (`WindowServer` is not root and needs `PRIV_WORK_INTERVAL`), and
  `IOCurrentTaskHasEntitlement` is always true.

Device tree: a node `arm-io/disp0` with `device_type` = `display-subsystem`. IOMobileFramebuffer.framework counts
displays there and otherwise finds none.

Userland:

- One instruction of SkyLight (WindowServer), changed in memory: `WSSystemCanCompositeWithMetal` aborts after 30 s without a GPU.
  At 0x18541abc4 (unslid, 22G74) `mov x0, #0` becomes `b 0x18541ac00`; SkyLight then uses its own software compositor.
- A second one: `WSCAWindowBacking::UpdateFlatteningIfNeeded`, at 0x1852eb2f8 `tbnz w8, #0, ...` becomes
  `b 0x1852eb334`, so windows are never flattened. Without it `WindowServer` crashes about a minute after the login
  screen appears (null pointer in `PopulateFlattenedContent`).
- `defaults write /Library/Preferences/.GlobalPreferences CAEnableIOSurfaceCompression -bool NO` (Apple's own switch);
  otherwise Core Animation creates surfaces in a format only Apple GPUs read.
- `/var/db/.AppleSetupDone`, otherwise `loginwindow` starts the Language Chooser of a new Mac.
- `loginwindow` must be started by `logind` (`/var/run/*.didRunThisBoot` absent, as after a real boot).
- `caffeinate -u -d`: nothing reports user activity yet, so the display goes to sleep.
- `com.apple.colorsync.displayservices` disabled: it and `WindowServer` call each other for ever (the display reports
  no colour attributes yet).
- The default wallpaper scaled down to the screen: decoding the original (6016x6016) did not finish under emulation.

Traps on the way:

- `lsd` asks once for its folder (`rootless_mkdir_datavault`, Sandbox call 261) and remembers a failure; it then never
  saves its database and every client rebuilds it. The policy must exist before `lsd` starts.
- The first start builds the LaunchServices and authorization databases, which takes very long under emulation. A login
  requested while `authd` is still importing gets the generic administrator dialog instead of the login screen.
- `securityd` needs the `sentinel` sysctl; without `securityd`, `trustd` hangs, and with it every signature check.
