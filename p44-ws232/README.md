# p44-ws232: framed RV1103B UART TX DMA prototype

Independent OpenWrt `kmod-p44-ws232` package, with module source in `src/`.
The driver package installs only the kernel module. The optional
`p44-ws232-utils` sub-package supplies `p44ws232-send` and `p44ws232-config`
and depends on the driver; selecting the driver does not select the utilities.
Uses the existing Rockchip DMAengine driver. No serial-core/kernel patch, no tty,
no PIO fallback, no default autoload or pinmux changes. Hardware validation is
pending. Initial backend is RV1103B UART0/1/2 (DesignWare). UART selection and
console/earlycon ownership are the DT/application author's responsibility; this
driver imposes no console-specific policy and never unbinds another owner.
No UART0 example is provided in this generic package.

## Wire format and API

The existing WS232 encoder (`p44ledchaintest`/application code) uses **7N1 at
3 Mbaud**, or 2.5 Mbaud for slow timing. This module accepts those already-encoded
bytes unchanged. It does not take RGB pixels or perform encoding. Keep the
existing external TX inversion circuit: ordinary UART idle high must become
WS28xx idle low. There is no internal polarity inversion in this prototype.

`/dev/p44ws232-uart0`, `/dev/p44ws232-uart1` or `/dev/p44ws232-uart2`, root read/write permissions 0600:

- One `write()` is one complete frame. It waits for the previous frame, if any,
  then for **only the remaining TReset** before copying the whole input and
  starting DMA. It returns the accepted byte count immediately after submission,
  while DMA is still transmitting. The caller may reuse its input and prepare the
  next frame; the driver's private coherent buffer stays immutable until DMA ends.
- Busy-write policy in release 2 is **wait**, not abort: a new write never cuts
  off the current frame. It can block for the remaining DMA/UART-drain time plus
  any remaining reset interval. No additional full reset wait is imposed when
  the deadline has already passed. All writers share the same serialization.
- TReset defaults to **120 microseconds**, configured with module `treset_us` or
  DT `plan44,treset-us`. The deadline is measured from observing transmitter-empty
  (FIFO plus shift register), not DMA completion or the time of the next write.
  Observation/scheduler latency can extend the actual idle time; this is a minimum,
  not a hard-real-time next-frame launch deadline. First write also checks reset.
- Default maximum 16384 encoded bytes (16 KiB). Oversize returns EMSGSIZE with no DMA.
  Size is configurable up to 1 MiB, subject to the provider's DMA mapping and
  segment limits (the current provider normally limits this to 64 KiB).
- `fsync()` explicitly waits for the currently accepted frame's DMA and UART
  drain and returns asynchronous errors. It does not force another reset sleep;
  the next write checks the same deadline. `close()` does not cancel or wait for
  the accepted frame. Device unbind/removal waits for drain and reset before
  releasing resources, even after the submitting file has been closed.
- Rejects O_NONBLOCK writes. No termios, read or poll interface. Configuration
  ioctls are described below. A signal
  can interrupt a writer waiting for the previous frame without cancelling that
  frame; successful write means accepted, not proof of completed transmission.
- A completion worker handles DMA/drain timeouts and faults the device until
  unbound/reloaded. Errors are logged and reported by a later write or fsync;
  there is no retry/PIO fallback. If DMA termination fails, the worker deliberately
  waits for real hardware completion, retaining buffer/module resources. Further
  writes, fsync or removal can then block until reboot if the controller never
  completes. This avoids freeing live DMA memory.
- Removal marks the device dead, joins the frame/worker, synchronizes callbacks,
  frees coherent memory and releases the channel/clocks. Existing idle file
  descriptors return ENODEV on subsequent nonempty writes.

At 3 Mbaud/7N1, the default 16 KiB holds 2048 RGB LEDs at eight encoded bytes
per LED and occupies about **49.2 ms** on the wire (roughly 20 FPS). A rare 64 KiB
configuration takes about 196.6 ms. Override `max_frame` or the DT property for
larger chains; size and desired refresh rate must be chosen together. DMA-backed does not itself prove
absence of FIFO underruns. Scope validation under competing load is required.

## Module-parameter setup

First enable the intended UART/pinctrl route through the application's existing
overlay mechanism. It must have its original resource, clock and `tx` DMA
properties. Stop tty users and finish in-flight output before transferring
ownership. The module never unbinds another driver automatically.

Example for UART1 (check that this is the route you intend on the actual board):

```sh
# Inspect ownership first; stop the owning application before the next commands.
readlink /sys/bus/platform/devices/20870000.serial/driver
# Restrict subsequent probes, then explicitly hand off the device.
echo p44-ws232 > /sys/bus/platform/devices/20870000.serial/driver_override
echo 20870000.serial > /sys/bus/platform/drivers/dw-apb-uart/unbind
insmod p44-ws232 uart=1 max_frame=16384 baud=3000000 treset_us=120
ls -l /dev/p44ws232-uart1
```

UART0 is `20540000.serial` / `uart=0`; UART2 is `20880000.serial` / `uart=2`. A disabled UART has no platform device:
module parameters do not invent a device, clocks or pinmux. An already-bound UART
returns EBUSY. There is no special rejection based on UART number or DT stdout-path.

Return to the normal UART driver after closing the WS232 device:

```sh
rmmod p44-ws232
echo > /sys/bus/platform/devices/20870000.serial/driver_override
echo 20870000.serial > /sys/bus/platform/drivers_probe
```

Restore the original application configuration and verify the tty before use.
Do not remove an overlay while its WS232 device has active users.

## DT setup

`examples/uart1-ws232.dtso` changes the selected existing UART node to
`compatible = "plan44,rv1103b-ws232"`, with **no** serial-driver fallback. It
inherits `reg`, DMA routing and both clocks, and explicitly selects UART1 M1
through `pinctrl-names = "default"` and `pinctrl-0 = <&uart1m1_xfer_pins>`.
Verify that route is free on the application hardware: the xfer group reserves
both RX and TX. A TX-only pinctrl group can avoid reserving unused RX.

Pinctrl properties in an overlay replace those on the targeted UART node. If
omitted, the base node's properties remain; this is DT merging, not inheritance
from another driver. Linux driver core `really_probe()` calls
`pinctrl_bind_pins(dev)` before our `ws_probe()`. With only a `default` state it
selects that state automatically, on behalf of the same platform device. The
WS232 probe does not need another pinctrl get/select call, and this does not
conflict with its MMIO/DMA acquisition. A conflicting GPIO or another peripheral
still owning the pins can prevent binding. If an `init` state is supplied, core
selects it before probe and switches to default after probe.

Apply the compatible/pinctrl overlay before binding. A live property update on
an already-bound device does not automatically rerun pinctrl or transfer driver
ownership; unbind/remove the old owner first or use boot-time setup.

### TX-only group hierarchy and runtime limitation

`rockchip,pins` belongs on a pin-group node below a function/container node below
`&pinctrl`, not on the UART node. The UART's `pinctrl-0` references that group.
Both can be defined by separate fragments of the same overlay; there is no
anonymous inline-group syntax within `pinctrl-0`.

`examples/uart1-m0-tx-only-boot.dtso` shows the complete hierarchy. Its tuple
`<0 RK_PB3 2 &pcfg_pull_up>` is UART1 **M0** TX (GPIO0_B3); M1 TX would instead
be `<1 RK_PB0 2 &pcfg_pull_up>`. A new single-pin group avoids claiming unused RX.

**That new-group example requires merging before kernel boot.** The current
Rockchip pinctrl driver parses group/function tables once at probe;
`rockchip_dt_node_to_map()` later looks up names in those cached tables. It has
no live group-registration path for newly added `dtbocfg` nodes. Offline DT
merging alone does not establish runtime support. For runtime overlays, define
the TX-only group in the boot/base DT first, then reference its exported label
from the runtime UART overlay. A group definition in the base DT describes a
mapping; it does not claim/mux the pin until selected by a consumer. The
boot-only example itself does not modify the running or boot/base DT.

The reviewed P44 Omega4 base DTS now supplies `uart0m2_ws232_pins`,
`uart1m1_ws232_pins` and `uart2m1_ws232_pins` below `/pinctrl/p44-ws232`.
Its board-specific runtime overlays can each reference one group independently.
The running firmware must contain that updated base DT first. Other boards must
likewise provide their groups at pinctrl probe time; the generic boot-only
example above does not add live group-registration support.

Optional properties override module defaults:

| Property | Default | Accepted |
| --- | --- | --- |
| `plan44,baud` | 3000000 | Positive, hardware-representable baud; no allowlist |
| `plan44,max-frame-bytes` | 16384 | 1..1048576, within DMA mapping/segment limits |
| `plan44,treset-us` | 120 | 50..1000000; choose for the actual LEDs |

Required inherited properties: `reg-shift = <2>`, `reg-io-width = <4>`,
`baudclk`/`apb_pclk` clocks, `tx` DMA channel, and the chosen default pinctrl state.
Only known RV1103B UART addresses with a 64-byte FIFO are accepted. The clock and
integer divisor must produce the requested baud when rounded to an integer;
sub-baud clock-fraction rounding is allowed. The baud clock rate is held exclusive. No
runtime clock gating during frames. System suspend is not supported/tested.

Use `uart=-1` (the default) for dedicated DT nodes. Apply at boot or create the
node through an overlay while the ordinary UART is disabled/unbound. Changing
`compatible` on an already-bound live node does not transfer driver ownership.
The overlay is an example, not automatically installed or applied by the package.

## Runtime baud and TReset configuration (release 6)

DT/module settings are **initial defaults**, not fixed for the lifetime of the
binding. Userspace can read/change settings without modifying DT or reloading:

```sh
p44ws232-config /dev/p44ws232-uart1
p44ws232-config -b 2800000 -t 150 /dev/p44ws232-uart1
# Change only TReset, preserving baud:
p44ws232-config -t 120 /dev/p44ws232-uart1
```

The optional `p44-ws232-utils` package installs `p44ws232-config`. The source
package stages the public header `src/p44ws232.h` as `<linux/p44ws232.h>` for
SDK builds, including driver-only builds. Example API use:

```c
#include <sys/ioctl.h>
#include <linux/p44ws232.h>

struct p44ws232_config cfg;
if (ioctl(fd, P44WS232_IOC_GET_CONFIG, &cfg) < 0) { /* handle errno */ }
cfg.baud = 2800000;
cfg.treset_us = 150;
if (ioctl(fd, P44WS232_IOC_SET_CONFIG, &cfg) < 0) { /* handle errno */ }
```

The ABI is two fixed-width 32-bit fields (8 bytes), with GET/SET request numbers
and a compat-pointer handler for 32-bit applications on a compat-enabled kernel.
SET needs a writable fd. Unknown requests return ENOTTY. Settings are per UART,
shared across its open fds and retained across close/open until rebind or another
SET; applications sharing a UART must coordinate their settings.

GET takes a consistent snapshot without itself joining active DMA; it still
serializes with other callers holding the writer lock. SET is
synchronous: it waits for the previous DMA/UART drain before touching clocks or
settings, and serializes with writes/removal. It changes baud and TReset together.
A signal while waiting leaves the old frame/settings intact. No frame is aborted.
Different UART instances retain independent settings.

There is **no baud-rate allowlist**, for ioctls or module/DT configuration. Zero
and multiplication-overflow values are invalid. The clock framework chooses the
source rate, then the UART divisor must reproduce the requested baud to the
nearest integer baud; impossible clock/divisor settings return an error such as
ERANGE/EBUSY. Small fractional-clock rounding is accepted. Format remains 7N1.
TReset retains its 50..1000000-us range; frame-buffer size remains a bind-time
allocation, not part of the ioctl.

If clock/register programming fails, the old baud is restored and software
settings remain unchanged. If restoration also fails, the device faults and
requires rebind/reload before more frames can be accepted. A failed SET must
therefore be checked by the application.

Increasing TReset extends the existing deadline from the last observed wire end;
it does not start a new full reset interval at ioctl time. Decreasing it never
shortens a reset already owed to the preceding frame. Subsequent frames use the
new value. If the old frame has been idle longer than both intervals, a settings
change adds no reset sleep.

`p44ledchaintest` 2.1-r6 and later leaves non-TTY settings alone with `-U`, and
sets 2.5 Mbaud / TReset=120 us once at setup when `-U -o` is supplied. Use the
ioctl/helper for other settings; no termios emulation is provided. Runtime
configuration, especially switching rates with other UART DMA active, still
needs hardware validation.

## Parallel UARTs

Multiple dedicated `plan44,rv1103b-ws232` DT nodes bind independently when the
module is loaded with its default `uart=-1`. Each has its own 16-KiB default
buffer, TX DMA channel, workqueue, writer lock, clocks and TReset deadline.
`/dev/p44ws232-uart1` and `/dev/p44ws232-uart2` can therefore have DMA underway
simultaneously. Writes only wait for the preceding frame on the same UART.
The `uart=N` module-parameter path selects one ordinary UART node; use dedicated
DT nodes for multiple UARTs, including UART0 when assigned by the application.

`examples/uart1-uart2-ws232.dtso` demonstrates UART1 M1 plus UART2 M0 with
explicit pinctrl. Review all those pins against other application functions.
Both streams share the DMA controller/interconnect, so simultaneous gapless
output must be checked on hardware under load; no synchronized frame-start API
is provided.

## Sending a test frame

The optional `p44-ws232-utils` package installs `p44ws232-send DEVICE FILE`:
it reads a whole regular file, then performs exactly one write, with no retry
of partial frames. By default it
returns after acceptance; add `--wait` to call fsync and wait for drain/errors. The existing
tty application must be adapted to omit termios and use this framed interface.
Do not rely on `cat`/`dd` chunk sizes for a larger-than-4-KiB test.

For a scope test with 1024 RGB LEDs, generate an 8192-byte encoded all-black
frame on a machine with Python, transfer it to the target, then send it:

```sh
python3 -c 'open("black-1024.ws232", "wb").write(bytes([0x5b])*8192)'
# On target, after transferring that file:
p44ws232-send --wait /dev/p44ws232-uart1 /tmp/black-1024.ws232
```

0x5b is the existing encoder's inverted 7-bit representation for three zero
WS28xx data bits. The UART still requires the external inverter.

## Build and validation

In an Omega4-configured buildroot:

```sh
./scripts/feeds update -i plan44
./scripts/feeds install -p plan44 kmod-p44-ws232
# Select Kernel modules -> Other modules -> kmod-p44-ws232 in menuconfig.
# Optionally select plan44 -> Utilities -> p44-ws232-utils.
# Use M for installable APKs, Y only for packages wanted in the image.
make package/feeds/plan44/p44-ws232/compile V=s
```

No feed fetch is needed for this local source. Use the module APK with its
matching firmware kernel/config; do not assume an older deployed image matches.
The repository's `validation/build-p44-ws232.py` can build this one package from
the saved Omega4 config without changing the active target config. It requires
the already-prepared external kernel/toolchain and does not build a world image.
By default it checks the driver-only build; pass `--with-utils` to build both
APKs and compile the optional utilities.

Host ASan/UBSan tests exercise the actual asynchronous write, completion worker,
join/fsync and removal functions with injected DMA/setup/termination/drain failures,
reset deadlines and 4-KiB-crossing sizes. The example overlay
resolves offline. These do not establish physical continuity or cancel/remove
behavior on silicon. Start hardware testing with a scope and a known short frame,
then 4095/4096/4097, 8/16/32/64 KiB, repeated frames and networking/flash/DMA load.
Check the actual baud, format, inversion, reset interval and DMA IRQ evidence.
