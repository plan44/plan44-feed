/*
 * Linux Kernel module for controlling a RCSwitch.
 *
 * Author:
 * 	Stefan Wendler (devnull@kaltpost.de)
 *
 * Credits:
 *
 * Most of the parts for sending command to the RCSwitches over RF are
 * taken from  r10r [rcswitch-pi] (https://github.com/r10r/rcswitch-pi)
 *
 * This software is licensed under the terms of the GNU General Public
 * License version 2, as published by the Free Software Foundation, and
 * may be copied, distributed, and modified under those terms.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 */

#include <linux/init.h>
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/gpio/consumer.h>
#include <linux/gpio/machine.h>
#include <linux/device.h>
#include <linux/delay.h>
#include <linux/spinlock.h>

#ifdef CONFIG_ARCH_BCM2835
#define RASPI
#endif

/* TX-GPIO to 434Mhz sender */
#ifdef RASPI
static int tx_gpio = 17;		/* RasPi */
#else
static int tx_gpio = 9;			/* Carambola */
#endif

/* EN-GPIO to 434Mhz sender */
#ifdef RASPI
static int en_gpio = -1;		/* RasPI, NO power management */
#else
static int en_gpio = 7;			/* Carambola */
#endif

/* Duration of a single pulse in usec */
static int pulse_duration = 350;

/* How many times to repeat a message */
static int tx_repeat = 10;

/* Controller label plus offsets; optional DT line names override offsets. */
#ifdef RASPI
static char *gpio_chip = "pinctrl-bcm2835";
#else
static char *gpio_chip;
#endif
static char *tx_line;
static char *en_line;
static struct device *rcswitch_dev;
static struct gpio_desc *tx_desc;
static struct gpio_desc *en_desc;
static struct gpiod_lookup_table rcswitch_gpios = {
    .dev_id = "rcswitch",
    .table = { {}, {}, {} },
};

module_param(gpio_chip, charp, 0);
MODULE_PARM_DESC(gpio_chip, "GPIO controller label (Pi 1-3: pinctrl-bcm2835; Pi 4: pinctrl-bcm2711)");
module_param(tx_gpio, int, 0);
MODULE_PARM_DESC(tx_gpio, "TX line offset within gpio_chip (not an absolute GPIO number)");
module_param(en_gpio, int, 0);
MODULE_PARM_DESC(en_gpio, "Enable line offset within gpio_chip (-1 disables enable)");
module_param(tx_line, charp, 0);
MODULE_PARM_DESC(tx_line, "TX GPIO line name; overrides gpio_chip/tx_gpio lookup");
module_param(en_line, charp, 0);
MODULE_PARM_DESC(en_line, "Enable GPIO line name; overrides gpio_chip/en_gpio lookup");

/* Module param for pulse duration */
module_param(pulse_duration, int, 0);
MODULE_PARM_DESC(pulse_duration, "Duration of a single pulse in usec. (default 350)");

/* Module param for TX-repeat */
module_param(tx_repeat, int, 0);
MODULE_PARM_DESC(tx_repeat, "Number of how many times a message is repeated (default 10).");

/* lock to prevent sending of more the one message at once over RF */
DEFINE_SPINLOCK(send_lock);

/* Central send method - for detais see below */
static void send(const char *command);


/* SYSFS: send command to switch */
static ssize_t sysfs_command_store(struct kobject *kobj, struct kobj_attribute *attr, const char *buf, size_t count)
{
    spin_lock(&send_lock);

    send(buf);

    spin_unlock(&send_lock);

    return count;
}

/* sysfs rejects world-writable attributes, including at runtime in Linux 6.12.
   Use root/group write access; deployments can adjust ownership if needed. */
static struct kobj_attribute command_attribute = __ATTR(command, 0220, NULL, sysfs_command_store);

/* SYSFS: get power state: on (1)/off (0)/disabled (-1) */
static ssize_t sysfs_power_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
    if(en_desc)
    {
        return sprintf(buf, "%d\n", gpiod_get_value(en_desc));
    }

    return sprintf(buf, "%d\n", -1);
}

/* SYSFS: set power state to on (1)/off (0) */
static ssize_t sysfs_power_store(struct kobject *kobj, struct kobj_attribute *attr, const char *buf, size_t count)
{
    if(en_desc && count >= 1)
    {
        if(buf[0] == '1')
        {
            gpiod_set_value(en_desc, 1);
        }
        else if(buf[0] == '0')
        {
            gpiod_set_value(en_desc, 0);
        }
    }

    return count;
}

static struct kobj_attribute power_attribute = __ATTR(power, 0664, sysfs_power_show ,sysfs_power_store);

/* SYSFS: List of all attributes exported to sysfs */
static struct attribute *attrs[] = {
    &command_attribute.attr,
    &power_attribute.attr,
    NULL,
};

/* SYSFS: Attributes for sysfs in a group */
static struct attribute_group attr_group = {
    .attrs = attrs,
};

/* SYSFS: Kernel object for sysfs */
static struct kobject *rcswitch_kobj;

/**
 * Sends a Tri-State "0" Bit
 *            _     _
 * Waveform: | |___| |___
 */
#define SEND_T0()	transmit(1,3); transmit(1,3)

/**
 * Sends a Tri-State "1" Bit
 *            ___   ___
 * Waveform: |   |_|   |_
 */
#define SEND_T1() 	transmit(3,1); transmit(3,1)

/**
 * Sends a Tri-State "F" Bit
 *            _     ___
 * Waveform: | |___|   |_
 */
#define SEND_TF() 	transmit(1,3); transmit(3,1)

/**
 * Sends a "Sync" Bit
 *                       _
 * Waveform Protocol 1: | |_______________________________
 *                       _
 * Waveform Protocol 2: | |__________
 */
#define SEND_SYNC() 	transmit(1,31)

/**
 * Make code-word out of a group, channel code and status
 */
static char *get_code_word(char* group, int channel_code, int status)
{
    int i = 0;
    int ret_pos = 0;
    static char ret[13];

    char* code[6] = { "FFFFF", "0FFFF", "F0FFF", "FF0FF", "FFF0F", "FFFF0" };

    if (channel_code < 1 || channel_code > 5)
    {
        return 0;
    }

    for (i = 0; i < 5; i++)
    {
        if (group[i] == '0')
        {
            ret[ret_pos++] = 'F';
        }
        else if (group[i] == '1')
        {
            ret[ret_pos++] = '0';
        }
        else
        {
            return 0;
        }
    }

    for (i = 0; i < 5; i++)
    {
        ret[ret_pos++] = code[channel_code][i];
    }

    if (status)
    {
        ret[ret_pos++] = '0';
        ret[ret_pos++] = 'F';
    }
    else
    {
        ret[ret_pos++] = 'F';
        ret[ret_pos++] = '0';
    }

    ret[ret_pos] = 0;

    return ret;
}


/**
 * Transmit high low/pulse, each a multible of pulse_duration.
 */
static void transmit(int high_count, int low_count)
{
    gpiod_set_value(tx_desc, 1);
    udelay(pulse_duration * high_count);
    gpiod_set_value(tx_desc, 0);
    udelay(pulse_duration * low_count);
}

/**
 * Sends a code word using 0, F or 1.
 */
static void send_tri_state(char* code_word)
{
    int repeat = 0;
    int i = 0;

    for(repeat = 0; repeat < tx_repeat; repeat++)
    {
        i = 0;
        while (code_word[i] != 0)
        {
            switch(code_word[i])
            {
            case '0':
                SEND_T0();
                break;
            case 'F':
                SEND_TF();
                break;
            case '1':
                SEND_T1();
                break;
            }
            i++;
        }
        SEND_SYNC();
    }
}

/**
 * Send string command to switch.
 *
 * Format is:
 *
 * AAAAACS
 *
 * Where:
 * AAAAA 	- address bits - e.g. '11111'
 * C		- channel A, B, C or D - e.g. 'A'
 *                instead of A, B, C, D one could also use 1, 2, 3 or 4
 * S		- state 1 (on) or 0 (off) - e.g. '1'
 *
 * Complete command string examples:
 *
 * '11111A0' 	- Switch channel A off for address '11111'
 * '11111B1' 	- Switch channel B on  for address '11111'
 */
static void send(const char *command)
{
    static char  address[] = {0, 0, 0, 0, 0, 0};
    int   channel = 0;
    int   state   = 0;
    int   i       = 0;

    if(strlen(command) < 7)
    {
        printk(KERN_ERR "rcswitch: Command lenght MUST be at least 7 characters\n");
        return;
    }

    /* copy address part */
    for(i = 0; i < 5; i++)
    {
        if(command[i] == '0' ||  command[i] == '1')
        {
            address[i] = command[i];
            // printk("address[%d] = command[%d] = %c\n", i, i, command[i]);
        }
        else
        {
            printk(KERN_ERR "rcswitch: invalid character in address part (only 0 and 1 allowed, but found %c)\n", command[i]);
            return;
        }
    }

    /* copy channel part */
    if(command[i] >= 'A' && command[i] <= 'D')
    {
        channel = command[i++] - 'A' + 1;
    }
    else if(command[i] >= '1' && command[i] <= '4')
    {
        channel = command[i++] - '1' + 1;
    }
    else
    {
        printk(KERN_ERR "rcswitch: invalid character in channel part (only A or 1, B or 2, C or 3 and D or 4 allowed, but found %c)\n", command[i]);
        return;
    }


    /* copy state part */
    if(command[i] == '0' || command[i] == '1')
    {
        state = command[i] - '0';
    }
    else
    {
        printk(KERN_ERR "rcswitch: invalid character in state part (only 0 and 1 allowed, but found %c)\n", command[i]);
        return;
    }

    // printk("Sending: address=%s, channel=%d, state=%d\n", address, channel, state);

    /* send it */
    send_tri_state(get_code_word(address, channel, state));
}

/**
 * Module init function
 */
/* Named-line lookups use U16_MAX; other lookups use a chip label and offset. */
static int configure_lookup(struct gpiod_lookup *lookup, const char *con_id,
                            const char *line, int offset)
{
    if (line && *line) {
        *lookup = GPIO_LOOKUP(line, U16_MAX, con_id, GPIO_ACTIVE_HIGH);
        return 0;
    }
    if (!gpio_chip || !*gpio_chip || offset < 0 || offset >= U16_MAX)
        return -EINVAL;
    *lookup = GPIO_LOOKUP(gpio_chip, offset, con_id, GPIO_ACTIVE_HIGH);
    return 0;
}

static void release_gpios(void)
{
    if (en_desc) {
        gpiod_set_value_cansleep(en_desc, 0);
        gpiod_put(en_desc);
    }
    if (tx_desc) {
        gpiod_set_value_cansleep(tx_desc, 0);
        gpiod_put(tx_desc);
    }
    root_device_unregister(rcswitch_dev);
    gpiod_remove_lookup_table(&rcswitch_gpios);
}

static int __init rcswitch_init(void)
{
    bool use_en = (en_line && *en_line) || en_gpio != -1;
    int ret;

    ret = configure_lookup(&rcswitch_gpios.table[0], "tx", tx_line, tx_gpio);
    if (ret)
        return ret;
    if (use_en) {
        ret = configure_lookup(&rcswitch_gpios.table[1], "en", en_line, en_gpio);
        if (ret)
            return ret;
    }

    gpiod_add_lookup_table(&rcswitch_gpios);
    rcswitch_dev = root_device_register("rcswitch");
    if (IS_ERR(rcswitch_dev)) {
        ret = PTR_ERR(rcswitch_dev);
        gpiod_remove_lookup_table(&rcswitch_gpios);
        return ret;
    }

    tx_desc = gpiod_get(rcswitch_dev, "tx", GPIOD_OUT_LOW);
    if (IS_ERR(tx_desc)) {
        ret = PTR_ERR(tx_desc);
        tx_desc = NULL;
        goto err_release;
    }
    /* udelay-based RF timing cannot use GPIO controllers that may sleep. */
    if (gpiod_cansleep(tx_desc)) {
        ret = -EOPNOTSUPP;
        goto err_release;
    }
    if (use_en) {
        en_desc = gpiod_get(rcswitch_dev, "en", GPIOD_OUT_LOW);
        if (IS_ERR(en_desc)) {
            ret = PTR_ERR(en_desc);
            en_desc = NULL;
            goto err_release;
        }
        if (gpiod_cansleep(en_desc)) {
            ret = -EOPNOTSUPP;
            goto err_release;
        }
        gpiod_set_value(en_desc, 1);
    }

    /* Publish callbacks only after all GPIOs are ready. */
    rcswitch_kobj = kobject_create_and_add("rcswitch", kernel_kobj);
    if (!rcswitch_kobj) {
        ret = -ENOMEM;
        goto err_release;
    }
    ret = sysfs_create_group(rcswitch_kobj, &attr_group);
    if (ret) {
        kobject_put(rcswitch_kobj);
        goto err_release;
    }
    pr_info("rcswitch: ready; tx_repeat=%d, command=/sys/kernel/rcswitch/command\n", tx_repeat);
    return 0;

err_release:
    pr_err("rcswitch: GPIO/sysfs initialization failed: %d\n", ret);
    release_gpios();
    return ret;
}

static void __exit rcswitch_exit(void)
{
    sysfs_remove_group(rcswitch_kobj, &attr_group);
    kobject_put(rcswitch_kobj);
    release_gpios();
}

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Stefan Wendler");
MODULE_DESCRIPTION("Control RCSwitch over 434MHz transmitter.");

module_init(rcswitch_init);
module_exit(rcswitch_exit);
