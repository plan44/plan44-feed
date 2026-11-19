// SPDX-License-Identifier: GPL-2.0-only
/* Complete-frame UART DMA for WS232. No tty buffering or PIO fallback. */
#include <linux/clk.h>
#include <linux/compat.h>
#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/dmaengine.h>
#include <linux/dma-mapping.h>
#include <linux/fs.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/kref.h>
#include <linux/jiffies.h>
#include <linux/limits.h>
#include <linux/ktime.h>
#include <linux/workqueue.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/property.h>
#include <linux/reset.h>
#include <linux/serial_reg.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include "p44ws232.h"

#define WS_CPR 0xf4
#define WS_DLF 0xc0
#define WS_REG_SIZE 0x100
#define WS_MAX_FRAME (1024 * 1024)

static const resource_size_t uart_bases[] = { 0x20540000, 0x20870000, 0x20880000 };
static int uart = -1;
module_param(uart, int, 0444);
MODULE_PARM_DESC(uart, "Select already-enabled, unbound RV1103B UART 0/1/2; -1: DT only");
static unsigned int baud = 3000000;
module_param(baud, uint, 0444);
MODULE_PARM_DESC(baud, "Initial baud rate, subject to clock/divisor capability (DT may override)");
static unsigned int max_frame = 16384;
module_param(max_frame, uint, 0444);
MODULE_PARM_DESC(max_frame, "Maximum complete encoded frame bytes (default 16384, max 1 MiB)");
static unsigned int treset_us = 120;
module_param(treset_us, uint, 0444);
MODULE_PARM_DESC(treset_us, "TReset minimum idle after shift-register drain (default 120 us)");

struct ws232 {
	struct miscdevice misc;
	struct kref refs;
	struct mutex lock;
	struct completion done, idle;
	struct work_struct finish_work;
	struct workqueue_struct *workqueue;
	ktime_t reset_after;
	ktime_t ended_at;
	unsigned long tx_timeout;
	int tx_result;
	struct device *dev;
	void __iomem *regs;
	struct dma_chan *chan;
	struct device *dma_dev;
	void *buffer;
	dma_addr_t buffer_dma;
	struct clk *baudclk, *pclk;
	struct reset_control *reset;
	u32 baud, max_frame, treset_us;
	bool dead, fault, active;
	char name[24];
};

static void ws_free(struct kref *refs)
{
	kfree(container_of(refs, struct ws232, refs));
}

static u32 ws_read(struct ws232 *ws, unsigned int reg)
{
	return readl(ws->regs + (reg << 2));
}

static void ws_write(struct ws232 *ws, unsigned int reg, u32 value)
{
	writel(value, ws->regs + (reg << 2));
}

static void ws_complete(void *arg)
{
	complete(arg);
}

static int ws_open(struct inode *inode, struct file *file)
{
	struct ws232 *ws = container_of(file->private_data, struct ws232, misc);
	int ret = 0;

	mutex_lock(&ws->lock);
	if (ws->dead)
		ret = -ENODEV;
	else {
		kref_get(&ws->refs);
		file->private_data = ws;
	}
	mutex_unlock(&ws->lock);
	return ret ? ret : stream_open(inode, file);
}

static int ws_release(struct inode *inode, struct file *file)
{
	struct ws232 *ws = file->private_data;

	kref_put(&ws->refs, ws_free);
	return 0;
}

/* Worker never takes the writer mutex: a subsequent writer may hold it while
 * waiting for idle. Publishing idle is its final access to transfer state.
 */
static void ws_finish(struct work_struct *work)
{
	struct ws232 *ws = container_of(work, struct ws232, finish_work);
	u32 status;
	int ret = 0, drain;

	if (!wait_for_completion_timeout(&ws->done, ws->tx_timeout)) {
		ret = dmaengine_terminate_sync(ws->chan);
		if (ret) {
			dev_err(ws->dev, "DMA stop failed (%d); waiting for hardware completion\n", ret);
			/* Keep buffer, device and module resources until truly quiescent. */
			wait_for_completion(&ws->done);
		}
		ret = -ETIMEDOUT;
	}
	/* DMA completion is FIFO delivery, not the last stop bit on the pin. */
	drain = readl_poll_timeout(ws->regs + (UART_LSR << 2), status,
				  status & UART_LSR_TEMT, 10, 100000);
	if (!ret)
		ret = drain;
	/* Observation is conservative: the wire became idle no later than now. */
	ws->ended_at = ktime_get();
	ws->reset_after = ktime_add_us(ws->ended_at, ws->treset_us);
	ws->tx_result = ret;
	if (ret) {
		ws->fault = true;
		dev_err(ws->dev, "asynchronous frame failed: %d; reload required\n", ret);
	}
	complete_all(&ws->idle);
}

/* Caller holds writer mutex. active is changed only by writers/removal;
 * transfer results are published by the worker through the idle completion.
 */
static int ws_wait_idle(struct ws232 *ws, bool interruptible)
{
	int ret;

	if (!ws->active)
		return 0;
	if (interruptible) {
		ret = wait_for_completion_interruptible(&ws->idle);
		if (ret)
			return ret;
	} else {
		wait_for_completion(&ws->idle);
	}
	ws->active = false;
	return ws->tx_result;
}

static void ws_wait_reset(struct ws232 *ws)
{
	s64 remaining;
	unsigned long us;

	while ((remaining = ktime_to_ns(ktime_sub(ws->reset_after, ktime_get()))) > 0) {
		us = DIV_ROUND_UP_ULL(remaining, 1000);
		usleep_range(us, us + 50);
	}
}

static bool ws_valid_config(u32 baudrate, u32 reset_us)
{
	return baudrate && baudrate <= U32_MAX / 16 &&
		reset_us >= 50 && reset_us <= 1000000;
}

/* Caller owns the baud clock exclusively, and has joined UART transmission. */
static int ws_program_baud(struct ws232 *ws, u32 baudrate)
{
	unsigned long target = (unsigned long)baudrate * 16;
	unsigned long rate, divisor;
	int ret;

	/* clk_set_rate temporarily lifts this consumer's own exclusive hold,
	 * while respecting other consumers' protection; no ownership gap.
	 */
	ret = clk_set_rate(ws->baudclk, target);
	if (ret)
		return ret;
	rate = clk_get_rate(ws->baudclk);
	divisor = DIV_ROUND_CLOSEST_ULL((u64)rate, target);
	if (!divisor || divisor > 65535 ||
	    DIV_ROUND_CLOSEST_ULL((u64)rate, divisor * 16) != baudrate)
		return -ERANGE;
	ws_write(ws, UART_LCR, UART_LCR_DLAB | UART_LCR_WLEN7);
	ws_write(ws, UART_DLL, divisor & 0xff);
	ws_write(ws, UART_DLM, divisor >> 8);
	writel(0, ws->regs + WS_DLF);
	ws_write(ws, UART_LCR, UART_LCR_WLEN7);
	if ((ws_read(ws, UART_LCR) & (UART_LCR_DLAB | 3)) != UART_LCR_WLEN7)
		return -EIO;
	return 0;
}

static int ws_reconfigure(struct ws232 *ws, const struct p44ws232_config *config)
{
	ktime_t deadline;
	int ret;

	ret = ws_wait_idle(ws, true);
	if (ret)
		return ret;
	if (ws->fault)
		return -EIO;
	if (config->baud != ws->baud) {
		ret = ws_program_baud(ws, config->baud);
		if (ret) {
			if (ws_program_baud(ws, ws->baud)) {
				ws->fault = true;
				dev_err(ws->dev, "baud rollback failed; reload required\n");
				return -EIO;
			}
			return ret;
		}
	}
	ws->baud = config->baud;
	ws->treset_us = config->treset_us;
	/* Extend from the last wire-end observation, not from ioctl time.
	 * Never shorten a reset interval already owed to the preceding frame.
	 */
	deadline = ktime_add_us(ws->ended_at, ws->treset_us);
	if (ktime_after(deadline, ws->reset_after))
		ws->reset_after = deadline;
	return 0;
}

static long ws_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct ws232 *ws = file->private_data;
	struct p44ws232_config config;
	void __user *ptr = (void __user *)arg;
	int ret;

	if (cmd != P44WS232_IOC_GET_CONFIG && cmd != P44WS232_IOC_SET_CONFIG)
		return -ENOTTY;
	if (cmd == P44WS232_IOC_SET_CONFIG) {
		if (!(file->f_mode & FMODE_WRITE))
			return -EBADF;
		if (copy_from_user(&config, ptr, sizeof(config)))
			return -EFAULT;
		if (!ws_valid_config(config.baud, config.treset_us))
			return -EINVAL;
	}
	if (mutex_lock_interruptible(&ws->lock))
		return -ERESTARTSYS;
	if (ws->dead) {
		ret = -ENODEV;
	} else if (cmd == P44WS232_IOC_GET_CONFIG) {
		config.baud = ws->baud;
		config.treset_us = ws->treset_us;
		ret = copy_to_user(ptr, &config, sizeof(config)) ? -EFAULT : 0;
	} else {
		ret = ws_reconfigure(ws, &config);
	}
	mutex_unlock(&ws->lock);
	return ret;
}

static unsigned long ws_timeout(size_t len, u32 baudrate)
{
	u64 ticks = DIV_ROUND_UP_ULL((u64)len * 9 * HZ, baudrate) + msecs_to_jiffies(500);

	return min_t(u64, ticks, MAX_SCHEDULE_TIMEOUT);
}

static ssize_t ws_send(struct file *file, const char __user *data, size_t len,
		       loff_t *offset)
{
	struct ws232 *ws = file->private_data;
	struct dma_async_tx_descriptor *desc;
	dma_cookie_t cookie;
	int ret;

	if (!len)
		return 0;
	if (len > ws->max_frame)
		return -EMSGSIZE;
	if (file->f_flags & O_NONBLOCK)
		return -EOPNOTSUPP;
	if (mutex_lock_interruptible(&ws->lock))
		return -ERESTARTSYS;
	if (ws->dead) {
		ret = -ENODEV;
		goto unlock;
	}
	/* First implementation waits instead of truncating an in-flight frame. */
	ret = ws_wait_idle(ws, true);
	if (ret)
		goto unlock;
	if (ws->fault) {
		ret = -EIO;
		goto unlock;
	}
	ws_wait_reset(ws);
	/* Entire frame is private and immutable before the first DMA request. */
	if (copy_from_user(ws->buffer, data, len)) {
		ret = -EFAULT;
		goto unlock;
	}
	desc = dmaengine_prep_slave_single(ws->chan, ws->buffer_dma, len,
			DMA_MEM_TO_DEV, DMA_PREP_INTERRUPT | DMA_CTRL_ACK);
	if (!desc) {
		ret = -EIO;
		goto unlock;
	}
	desc->callback = ws_complete;
	desc->callback_param = &ws->done;
	dma_wmb();
	cookie = dmaengine_submit(desc);
	ret = dma_submit_error(cookie);
	if (ret)
		goto unlock;
	reinit_completion(&ws->done);
	reinit_completion(&ws->idle);
	ws->tx_result = 0;
	/* WS232 is 7N1: nine wire bits per encoded byte. */
	ws->tx_timeout = ws_timeout(len, ws->baud);
	ws->active = true;
	dma_async_issue_pending(ws->chan);
	/* Ordered queue permits requeueing after idle while the previous worker
	 * is returning, without concurrent execution of this work item.
	 */
	queue_work(ws->workqueue, &ws->finish_work);
	ret = len; /* Accepted, not yet transmitted. Caller may prepare next frame. */
unlock:
	mutex_unlock(&ws->lock);
	return ret;
}

static int ws_fsync(struct file *file, loff_t start, loff_t end, int datasync)
{
	struct ws232 *ws = file->private_data;
	int ret;

	if (mutex_lock_interruptible(&ws->lock))
		return -ERESTARTSYS;
	if (ws->dead)
		ret = -ENODEV;
	else {
		ret = ws_wait_idle(ws, true);
		if (!ret && ws->fault)
			ret = -EIO;
	}
	mutex_unlock(&ws->lock);
	return ret;
}

static const struct file_operations ws_fops = {
	.owner = THIS_MODULE,
	.open = ws_open,
	.release = ws_release,
	.write = ws_send,
	.fsync = ws_fsync,
	.unlocked_ioctl = ws_ioctl,
	.compat_ioctl = compat_ptr_ioctl,
};

static void ws_clocks_off(struct ws232 *ws)
{
	reset_control_assert(ws->reset);
	clk_disable_unprepare(ws->baudclk);
	clk_rate_exclusive_put(ws->baudclk);
	clk_disable_unprepare(ws->pclk);
}

static int ws_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct resource *res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	struct dma_slave_config cfg = { };
	struct dma_slave_caps caps;
	struct ws232 *ws;
	u32 shift, width, cpr, status;
	int id, ret;
	bool dedicated = of_device_is_compatible(dev->of_node, "plan44,rv1103b-ws232");

	if (!res || resource_size(res) < WS_REG_SIZE)
		return -EINVAL;
	for (id = 0; id < ARRAY_SIZE(uart_bases); id++)
		if (res->start == uart_bases[id])
			break;
	if (id == ARRAY_SIZE(uart_bases) || (!dedicated && uart != id))
		return -ENODEV;
	if (device_property_read_u32(dev, "reg-shift", &shift) || shift != 2 ||
	    device_property_read_u32(dev, "reg-io-width", &width) || width != 4)
		return -EINVAL;
	ws = kzalloc(sizeof(*ws), GFP_KERNEL);
	if (!ws)
		return -ENOMEM;
	ws->dev = dev;
	kref_init(&ws->refs);
	mutex_init(&ws->lock);
	init_completion(&ws->done);
	init_completion(&ws->idle);
	INIT_WORK(&ws->finish_work, ws_finish);
	ws->baud = baud;
	ws->max_frame = max_frame;
	ws->treset_us = treset_us;
	device_property_read_u32(dev, "plan44,baud", &ws->baud);
	device_property_read_u32(dev, "plan44,max-frame-bytes", &ws->max_frame);
	device_property_read_u32(dev, "plan44,treset-us", &ws->treset_us);
	if (!ws_valid_config(ws->baud, ws->treset_us) ||
	    !ws->max_frame || ws->max_frame > WS_MAX_FRAME) {
		ret = -EINVAL;
		goto free;
	}
	ws->regs = devm_ioremap_resource(dev, res);
	if (IS_ERR(ws->regs)) {
		ret = PTR_ERR(ws->regs);
		goto free;
	}
	ws->baudclk = devm_clk_get(dev, "baudclk");
	ws->pclk = devm_clk_get(dev, "apb_pclk");
	ws->reset = devm_reset_control_array_get_optional_exclusive(dev);
	if (IS_ERR(ws->baudclk) || IS_ERR(ws->pclk) || IS_ERR(ws->reset)) {
		ret = IS_ERR(ws->baudclk) ? PTR_ERR(ws->baudclk) :
			IS_ERR(ws->pclk) ? PTR_ERR(ws->pclk) : PTR_ERR(ws->reset);
		goto free;
	}
	ret = clk_prepare_enable(ws->pclk);
	if (ret)
		goto free;
	ret = clk_set_rate_exclusive(ws->baudclk, (unsigned long)ws->baud * 16);
	if (ret)
		goto pclk_off;
	ret = clk_prepare_enable(ws->baudclk);
	if (ret)
		goto rate_put;
	ret = reset_control_deassert(ws->reset);
	if (ret)
		goto clocks_off;
	cpr = readl(ws->regs + WS_CPR);
	if (((cpr >> 16) & 0xff) * 16 != 64) {
		ret = -ENODEV;
		goto clocks_off;
	}
	/* No active UART traffic may survive handover. */
	ret = readl_poll_timeout(ws->regs + (UART_LSR << 2), status,
				status & UART_LSR_TEMT, 10, 100000);
	if (ret)
		goto clocks_off;
	ws_write(ws, UART_LCR, UART_LCR_WLEN7); /* Clear any stale DLAB first. */
	ws_write(ws, UART_IER, 0);
	ws_write(ws, UART_MCR, 0); /* No hardware flow control or RS485 delays. */
	ws_write(ws, UART_FCR, UART_FCR_ENABLE_FIFO | UART_FCR_CLEAR_RCVR |
		 UART_FCR_CLEAR_XMIT | UART_FCR_R_TRIG_10);
	ret = ws_program_baud(ws, ws->baud);
	if (ret)
		goto clocks_off;
	ws->chan = dma_request_chan(dev, "tx");
	if (IS_ERR(ws->chan)) {
		ret = PTR_ERR(ws->chan);
		goto clocks_off;
	}
	ws->dma_dev = dmaengine_get_dma_device(ws->chan);
	ret = dma_get_slave_caps(ws->chan, &caps);
	if (ret)
		goto channel_put;
	if (!caps.cmd_terminate || !(caps.directions & BIT(DMA_MEM_TO_DEV)) ||
	    !(caps.dst_addr_widths & BIT(DMA_SLAVE_BUSWIDTH_1_BYTE))) {
		ret = -EOPNOTSUPP;
		goto channel_put;
	}
	if (ws->max_frame > dma_max_mapping_size(ws->dma_dev) ||
	    ws->max_frame > dma_get_max_seg_size(ws->dma_dev)) {
		ret = -E2BIG;
		goto channel_put;
	}
	cfg.direction = DMA_MEM_TO_DEV;
	cfg.dst_addr = res->start;
	cfg.dst_addr_width = DMA_SLAVE_BUSWIDTH_1_BYTE;
	cfg.dst_maxburst = 16; /* Same as existing 64-byte FIFO dw8250 setup. */
	ret = dmaengine_slave_config(ws->chan, &cfg);
	if (ret)
		goto channel_put;
	ws->buffer = dma_alloc_coherent(ws->dma_dev, ws->max_frame,
				       &ws->buffer_dma, GFP_KERNEL);
	if (!ws->buffer) {
		ret = -ENOMEM;
		goto channel_put;
	}
	/* First write must also observe reset idle since UART setup. */
	ws->ended_at = ktime_get();
	ws->reset_after = ktime_add_us(ws->ended_at, ws->treset_us);
	snprintf(ws->name, sizeof(ws->name), "p44ws232-uart%d", id);
	ws->workqueue = alloc_ordered_workqueue(ws->name, WQ_MEM_RECLAIM);
	if (!ws->workqueue) {
		ret = -ENOMEM;
		goto buffer_free;
	}
	ws->misc.minor = MISC_DYNAMIC_MINOR;
	ws->misc.name = ws->name;
	ws->misc.fops = &ws_fops;
	ws->misc.parent = dev;
	ws->misc.mode = 0600;
	ret = misc_register(&ws->misc);
	if (ret) {
		destroy_workqueue(ws->workqueue);
		goto buffer_free;
	}
	platform_set_drvdata(pdev, ws);
	dev_info(dev, "/dev/%s: %u baud 7N1, max %u bytes, TReset %u us; external inversion required\n",
		 ws->name, ws->baud, ws->max_frame, ws->treset_us);
	return 0;

buffer_free:
	dma_free_coherent(ws->dma_dev, ws->max_frame, ws->buffer, ws->buffer_dma);
channel_put:
	dma_release_channel(ws->chan);
clocks_off:
	ws_clocks_off(ws);
	goto free;
rate_put:
	clk_rate_exclusive_put(ws->baudclk);
pclk_off:
	clk_disable_unprepare(ws->pclk);
free:
	kref_put(&ws->refs, ws_free);
	return dev_err_probe(dev, ret, "WS232 setup failed\n");
}

static void ws_remove(struct platform_device *pdev)
{
	struct ws232 *ws = platform_get_drvdata(pdev);

	mutex_lock(&ws->lock);
	ws->dead = true;
	/* No writer can queue another frame after this point. */
	ws_wait_idle(ws, false);
	ws_wait_reset(ws);
	ws_write(ws, UART_IER, 0);
	ws_write(ws, UART_FCR, 0);
	mutex_unlock(&ws->lock);
	misc_deregister(&ws->misc);
	destroy_workqueue(ws->workqueue);
	dmaengine_synchronize(ws->chan);
	dma_free_coherent(ws->dma_dev, ws->max_frame, ws->buffer, ws->buffer_dma);
	dma_release_channel(ws->chan);
	ws_clocks_off(ws);
	kref_put(&ws->refs, ws_free);
}

static const struct of_device_id ws_of_match[] = {
	{ .compatible = "plan44,rv1103b-ws232" },
	/* Only selected uart=N is accepted for the module-parameter path. */
	{ .compatible = "rockchip,rv1103b-uart" },
	{ }
};
MODULE_DEVICE_TABLE(of, ws_of_match);

static struct platform_driver ws_driver = {
	.probe = ws_probe,
	.remove = ws_remove,
	.driver = { .name = "p44-ws232", .of_match_table = ws_of_match },
};

static int __init ws_init(void)
{
	struct device_node *np;
	struct platform_device *selected = NULL;
	struct resource res;
	int ret;

	/* Keep the -1 DT-only sentinel signed when checking the array bound. */
	if (uart < -1 || uart >= (int)ARRAY_SIZE(uart_bases))
		return -EINVAL;
	if (uart >= 0) {
		for_each_compatible_node(np, NULL, "rockchip,rv1103b-uart") {
			if (!of_address_to_resource(np, 0, &res) && res.start == uart_bases[uart]) {
				selected = of_find_device_by_node(np);
				of_node_put(np);
				break;
			}
		}
		if (!selected) {
			pr_err("p44-ws232: UART must be enabled through DT/pinctrl first\n");
			return -ENODEV;
		}
		device_lock(&selected->dev);
		ret = selected->dev.driver ? -EBUSY : 0;
		device_unlock(&selected->dev);
		if (ret) {
			pr_err("p44-ws232: UART is bound; stop users and unbind serial driver first\n");
			goto put;
		}
	}
	ret = platform_driver_register(&ws_driver);
	if (!ret && selected) {
		device_lock(&selected->dev);
		ret = selected->dev.driver == &ws_driver.driver ? 0 : -ENODEV;
		device_unlock(&selected->dev);
		if (ret)
			platform_driver_unregister(&ws_driver);
	}
put:
	if (selected)
		put_device(&selected->dev);
	return ret;
}
module_init(ws_init);

static void __exit ws_exit(void)
{
	platform_driver_unregister(&ws_driver);
}
module_exit(ws_exit);

MODULE_DESCRIPTION("RV1103B frame-atomic 7N1 UART DMA for externally inverted WS232");
MODULE_AUTHOR("plan44.ch");
MODULE_LICENSE("GPL");
