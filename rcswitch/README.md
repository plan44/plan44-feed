**Note by luz@plan44.ch, March 2018, Sept 2022:** this OpenWrt package is a kernel-module-only
extract of Stefan Wendler's original project `rcswitch-kmod`, which can be found
on [github.com/wendlers/rcswitch-kmod](https://github.com/wendlers/rcswitch-kmod).

Full credits to Stefan Wendler <sw@kaltpost.de> for this kernel module!

Linux 6.12 / Raspberry Pi migration notes (November 2026)
------------------------------------------------------

Release 4 acquires GPIOs before publishing sysfs callbacks and unwinds all
resources on initialization failure. A failed GPIO request in older releases
left sysfs entries pointing into an unloaded module. Unloading now removes the
sysfs group before releasing GPIOs.

The attributes now use modes 0220 (`command`) and 0664 (`power`). Linux 6.12
warns about and masks world-write permissions at runtime, so the old compile-time
permission-check override is no longer sufficient. Root retains write access;
adjust group ownership where non-root application access is required.

Release 5 replaces global GPIO numbers with the kernel GPIO descriptor consumer
API. No userspace libgpiod library is required. RF pulse generation remains in
the kernel and the sysfs command interface is unchanged.

Choose either a controller label and chip-relative offset:

```sh
# Pi 1/2/3 (BCM GPIO17, not physical header pin 17)
insmod rcswitch gpio_chip=pinctrl-bcm2835 tx_gpio=17 en_gpio=-1
# Pi 4
insmod rcswitch gpio_chip=pinctrl-bcm2711 tx_gpio=17 en_gpio=-1
```

Or use the GPIO line name supplied by the board DT:

```sh
insmod rcswitch tx_line=GPIO17 en_gpio=-1
```

`tx_line` overrides the controller/offset lookup for TX. `en_line` similarly
selects an optional enable line by name and enables it even with `en_gpio=-1`.
Named-line lookup uses the first matching name in the system; if names are
ambiguous, use the explicit controller-label/offset form. Names are case-sensitive.
Use `gpioinfo` (if installed) or the gpiochip sysfs `label` files to inspect the
live board. DT source labels such as `&gpio` are not controller label strings.

**Compatibility change:** `tx_gpio` and `en_gpio` now mean chip-relative offsets,
not absolute Linux GPIO numbers. Do not add the dynamic controller base. Existing
Pi configurations using BCM pin numbers work with the appropriate `gpio_chip`;
configurations containing absolute numbers must be updated. Pi defaults are
`pinctrl-bcm2835`, TX offset 17, enable disabled. Other platforms must specify
`gpio_chip` or named lines explicitly; there is no implicit global-number fallback.

Only non-sleeping GPIO controllers are supported, preserving the udelay-based
pulse path. GPIO ownership is acquired through gpiod_get/put; initialization
failure and unload remove callbacks before releasing resources. RF timing,
GPIO selection, failure cleanup and unload/reload still need hardware checks.

This README is also an extract of the original, containing the relevant parts for
operating the kernel module via sysfs, but leaves out information which only applies
to the original project.

RCSwitch Linux Kernel module - operates 434MHz RCSwitches
=========================================================
18.07.2014 Stefan Wendler
sw@kaltpost.de

Kernel module to operate RC power outlets (switches) through SYSFS. The module
was devoped for a MIPS based Carambola board, but should run on any other Linux
board as well.

The module exports a command interface to the sysfs which allows sending on/off
commands to the RC swtiches. For example:


	# turn switch off
	echo "11111A0" > /sys/kernel/rcswitch/command

	# turn switch on
	echo "11111A1" > /sys/kernel/rcswitch/command


Credits:

Most of the parts for sending command to the RCSwitches over RF are
taken from r10r [rcswitch-pi] (https://github.com/r10r/rcswitch-pi)


Loading the module on the target
--------------------------------

To load the kernel module at bootup, add the following to
`/etc/rc.local` (before the `exit 0` statement):

	insmod /opt/rcswitch/module/rcswitch.ko

The module knows the following parameters:

	tx_gpio		- TX chip-relative offset (Pi default 17; other platforms 9). (int)

	en_gpio		- Enable chip-relative offset (Pi default -1; other platforms 7). (int)
			  Note: use -1 to disable use of enable GPIO.

	pulse_duration	- Duration of a single pulse in usec. (default 350) (int)

	tx_repeat	- Number of how many times a message is repeated (default 10). (int)


E.g. if connected to CTS/RTS on the Carambola:

	insmod /opt/rcswitch/module/rcswitch.ko gpio_chip=<controller-label> tx_gpio=9 en_gpio=7

Or if TX is connected to pin 17 on RasPi, and Vcc to 5V:

	insmod /opt/rcswitch/module/rcswitch.ko gpio_chip=pinctrl-bcm2835 tx_gpio=17 en_gpio=-1


Usage
-----

The module exports two entries to the sysfs (under `/sys/kernel/rcswitch`):

	command - Write Only. Accepts commands as defined below.

	power   - Read/Write. If the module was given a "en_gpio"i writing to `power`
            could be used to enable (1)/disable (0) the RF module. Reading from
 	          `power` will return the current state (1=enabled, 0=disabled).


The command format is defined as follows:

A command string has teh format: AAAAACS

 Where:

    AAAAA  - address bits as set on the outlets DIP switches - e.g. '11111'
    C      - channel A, B, C or D as set on the outlets DIP switches - e.g. 'A'
             instead of A, B, C, D one could also use 1, 2, 3 or 4
    S      - state 1 (on) or 0 (off) - e.g. '1'

Complete command string examples:

    '11111A0' - Switch channel A off for address '11111'
    '1111111' - Same as above
    '11111B1' - Switch channel B on  for address '11111'
    '1111121' - Same as above

Commands are send to through the kernel modules sysfs entry at: /sys/kernel/rcswitch/command

Examples:

    echo "11111A0" > /sys/kernel/rcswitch/command
    echo "11111A1" > /sys/kernel/rcswitch/command

