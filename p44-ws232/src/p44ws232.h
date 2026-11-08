/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
#ifndef _UAPI_P44WS232_H
#define _UAPI_P44WS232_H

#include <linux/types.h>
#include <linux/ioctl.h>

/* Settings belong to the UART device, shared by all its open files.
 * SET waits for the previous frame's DMA and UART drain; no mid-frame changes.
 * Baud must be positive and achievable by the clock/divisor hardware.
 * TReset range: 50..1000000 microseconds. No buffer-size change through ioctl.
 */
struct p44ws232_config {
	__u32 baud;
	__u32 treset_us;
};

#define P44WS232_IOC_GET_CONFIG _IOR('W', 0, struct p44ws232_config)
#define P44WS232_IOC_SET_CONFIG _IOW('W', 1, struct p44ws232_config)

#endif
