# hidrelay-fw

Bluetooth-to-USB HID relay firmware.

The device pairs with Bluetooth keyboards, mice, and trackpads, then exposes them to the USB host as HID devices.

If this project is useful to your HID, accessibility, or embedded work, please star the repository.
Public adoption helps the project.

## Basics

- Bare-metal firmware: no Linux kernel, userspace services, init system, or device tree in the runtime path.
- Bluetooth and USB are driven directly from the firmware event loop.
- Independent support for Apple Magic accessories (Classic pairing only).

## Installation

### Raspberry Pi Pico W / Pico 2 W

1. Download [⬇ Pico W firmware](https://github.com/nkatchik/hidrelay-fw/releases/latest/download/hidrelay-fw-pico-w.uf2) / [⬇ Pico 2 W firmware](https://github.com/nkatchik/hidrelay-fw/releases/latest/download/hidrelay-fw-pico-2-w.uf2).
2. Hold `BOOTSEL` button while plugging the board into USB.
3. Wait for the `RPI-RP2` / `RP2350` drive to appear.
4. Drag the downloaded UF2 onto that drive.

The board will reboot into the firmware. That's it!

To test changes from a branch, [build the firmware from source](doc/build.md)
and use the UF2 from `build/release/` in step 4. The download links above
point to the latest upstream release.

## Usage

The `BOOTSEL` button controls pairing and reset flows:

- Hold **1 second**: enter BLE pairing mode.
- Hold **3 seconds**: switch to Classic pairing mode.
- Hold **8 seconds**: factory reset pairing and Bluetooth security state.

BLE and Classic pairing modes are intentionally exclusive.

### Apple Magic Keyboard

Classic pairing mode only.

macOS's media/function-key checkbox is not respected through this firmware.
Use `Fn` + `Esc` to toggle the relay-side top-row mode.

| Shortcut | USB host key |
| --- | --- |
| `Fn` + `Esc` | Toggle top row between media keys and F1-F12 |
| `Fn` + `Left` | Home |
| `Fn` + `Right` | End |
| `Fn` + `Up` | Page Up |
| `Fn` + `Down` | Page Down |
| `Fn` + `Backspace` | Forward Delete |
| `Eject ⏏` | Lock Screen |
| `Media 5` | Voice Assistant |
| `Media 6` | Do Not Disturb |

The navigation mappings emit the same standard HID keys on every USB host.
Other held modifiers, such as Shift and Control, are preserved.

### Apple Magic Mouse (experimental)

Hold `BOOTSEL` for 3 seconds to enter Classic pairing mode. The relay sends
standard USB mouse events for pointer movement, left and right clicks, and
vertical and horizontal scrolling. No Apple driver is required on the host.

Slide one finger up or down to scroll vertically, or sideways to pan.
Once the relay detects a scroll direction, it locks the axis. You can
reverse direction on that axis. Lift your finger and touch again to change
axes. Scrolling pauses while a button is held or multiple fingers touch
the mouse. The relay does not generate momentum scrolling or gesture
shortcuts.

For Magic Mouse 2 and USB-C Magic Mouse, the relay checks that the USB
descriptor declares input report `0x90` with a two-byte payload. On Magic
Mouse 2 this report appears in collection `FF00:0014` as
`90 <status> <percent>`. The relay preserves both bytes and holds the latest
report for each Bluetooth connection. It offers that report to the host on
a new USB mount, including after a KVM switch. Hosts can also request the
latest value with `GET_REPORT(Input, 0x90)`. No Bluetooth polling is needed.

Before the first reading, `GET_REPORT` returns only the report ID. APIs
that zero-pad the response and hide its length can show `90 00 00` for
both an empty cache and a real 0% reading. An interrupt input report with
these three bytes means 0%.

The USB-C Magic Mouse and Magic Mouse 2 (Lightning) were tested with a Pico 2 W
through a USB KVM on Windows and Ubuntu. Battery reporting was verified on
the Lightning model. On Ubuntu, the percentage appeared in Power settings,
but charging status could remain stale after a KVM switch until the next
update. The original Magic Mouse is covered by replay tests only.

### Apple Magic Trackpad

Classic pairing mode only.

Magic Trackpad gestures are not passed through to the USB host as native
gestures. The firmware interprets trackpad input and does best-effort emulation
using ordinary USB mouse and keyboard output.

Gesture emulation expects these shortcuts to be enabled or available on macOS:

| Trackpad input | Firmware emits | Expected macOS action |
| --- | --- | --- |
| Three-finger swipe up | `Control` + `Up Arrow` | Mission Control |
| Three-finger swipe down | `Control` + `Down Arrow` | Application windows / App Expose |
| Three-finger swipe left | `Control` + `Right Arrow` | Move right a space |
| Three-finger swipe right | `Control` + `Left Arrow` | Move left a space |
| Pinch out | `Command` + `=` | Zoom In in the active app |
| Pinch in | `Command` + `-` | Zoom Out in the active app |

## Documentation

- [Architecture](doc/architecture.md)
- [Build and release](doc/build.md)
- [Soak testing](doc/soak.md)

## License

See [LICENSE](LICENSE).
