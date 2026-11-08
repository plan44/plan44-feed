p44ledchaintest
===============

This is a small utility indended for testing the p44-ledchain smart LED chain kernel driver for MT7688 SoC (and possibly other smart LED chain drivers using the same interface), or (with the -U option) any UART that
can do 7-N-1 @ 3Mbaud (2.5MBaud for WS2812).

(c) 2017-2025 by luz@plan44.ch

## Usage

To get help, just type

    p44ledchaintest -h

The simplest way to use the utility is just providing one (or multiple) led devices. In this mode, up to 720 LEDs will be set to bright red:

    p44ledchaintest /dev/ledchain0

or, in UART mode

    p44ledchaintest -U /dev/ttyS3

or, in UART mode for older chips (WS2812)

    p44ledchaintest -U -o /dev/ttyS3

`-U` also supports p44-ws232 devices, for example:

    p44ledchaintest -U -n 1024 -r 0 -S /dev/p44ws232-uart1

For a non-TTY p44-ws232 fd, `-U -o` sends one SET_CONFIG ioctl during setup,
setting **2.5 Mbaud and TReset=120 us**. Without `-o`, no configuration ioctl is
issued: the driver's existing baud and TReset are preserved, including custom
settings. SET failure is reported before transmitting; ordinary TTY setup keeps
its existing behaviour. The OpenWrt recipe sets `ENABLE_P44_WS232=1` only when
`CONFIG_PACKAGE_kmod-p44-ws232` is selected as Y or M. A conditional build
dependency stages the public `<linux/p44ws232.h>` header before compilation.
Other builds use `ENABLE_P44_WS232=0`, need no driver header, and retain ordinary
UART/raw LED support. No driver package is selected by this utility.
Standalone builds default to disabled; to enable, provide
`CPPFLAGS="-DENABLE_P44_WS232=1 -I/path/to/target-sysroot/usr/include"` with a
matching compiler/sysroot.


**Note**: if the p44-ledchain driver is in *variable led type mode*, the data stream always needs to contain a header specifying the led type parameters. See p44-ledchain README for details. This header can be sent with *p44ledchaintest* using the `-H` option:

    p44ledchaintest -H 0203000000 /dev/ledchain0

(0203000000 is the header for WS2813 GRB chains)
For the following examples, I do not show the -H option, but if p44-ledchain modules is initialized in *variable led type mode*, it needs to be included.

You can set a different color using the -c option

    p44ledchaintest -c FFEE00  /dev/ledchain0

To stress test a led chain (to spot occasional flickering e.g. when the tmaxpassive time is too long for old WS2812 chains etc.), *p44ledchaintest* can do repeated updates using the `-r` and `-i` options.

To get more interesting visual output than just a single color, there are the `-S` (single wandering LED) and `-F` (fill up).

Instead of the default colors (blue background, red foreground), `-c rrggbb` and `-b rrggbb` can be used to specify other colors. `-s rrggbb` can be used to add a color increment at each step.

So to have a light blue dot wandering over a pink background of the first 50 leds, updating every 25mS and repeating forever (until you hit `^C`) you could type:

    p44ledchaintest -n 50 -r 0 -i 25 -c 0055FF -b 330033 -S /dev/ledchain0

To see some statistics about timing use the `-v` option.

### 4-channel RGBW LEDs (such as SK6812)

Use `-4` for 4-channel LEDs. With these, the color options (`-c`, `-b`, `-s`) take a fourth byte representing the white channel.

### 16bit resolution LEDs (such as WS2816)

Use `-2` for LED which have 16 bit resolution, i.e. 2 bytes per color component.

The color options (`-c`, `-b`, `-s`) still remain 8bit, but you can use the `-g` option to convert the 8-bit color value into a 16-bit PWM value with better perceived brightness resolution at low levels.

Without `-g`, the 8-bit color value will just be multiplied by 256 for 16-bit LEDs.

You can also use the `-Crr,gg,bb,ww` option to specify the 16bit PWM values directly (in decimal)

