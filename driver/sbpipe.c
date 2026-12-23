// SPDX-License-Identifier: GPL-2.0
/*
 * sbpipe.c - Thread-safe ring-buffer character device driver.
 *
 * Provides two independent stream devices (/dev/sbpipe0 and /dev/sbpipe1).
 * Supports concurrent I/O, atomic writes, blocking/non-blocking operations,
 * poll, EOF handling and safe user-space data transfer.
 */

#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/errno.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/poll.h>
#include <linux/sched/signal.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/version.h>
#include <linux/wait.h>

#define SBPIPE_NUM_DEVS    2
#define SBPIPE_ATOMIC_MAX  64U
#define SBPIPE_DEV_NAME    "sbpipe"
#define SBPIPE_CLASS_NAME  "sbpipe"

/* Configurable ring buffer capacity per device. */
static unsigned int capacity = 4096;
module_param(capacity, uint, 0444);
MODULE_PARM_DESC(capacity, "Ring buffer capacity in bytes per device (default: 4096)");

/*
 * Per-device state:
 * - cdev/device: Character device registration.
 * - lock: Protects shared buffer data and counters.
 * - read_wq/write_wq: Wait queues for blocking I/O.
 * - buf: Circular buffer storage.
 * - head/tail/count: Ring buffer management.
 * - readers/writers: Active reader and writer counters.
 */
struct sbpipe_dev {
	struct cdev cdev;
	struct device *device;
	struct mutex lock;
	wait_queue_head_t read_wq;
	wait_queue_head_t write_wq;
	u8 *buf;
	size_t capacity;
	size_t head;
	size_t tail;
	size_t count;
	unsigned int readers;
	unsigned int writers;
};

/* Global character device number and device class. */
static dev_t sbpipe_devt;
static struct class *sbpipe_class;

/* State of the two independent devices. */
static struct sbpipe_dev sbpipe_devs[SBPIPE_NUM_DEVS];

/*
 * Synchronization helpers.
 * SBPIPE_BUG_NOLOCK disables mutex operations for race-condition testing.
 */
#ifdef SBPIPE_BUG_NOLOCK
static inline int sbpipe_lock_interruptible(struct sbpipe_dev *dev)
{
	(void)dev;
	return 0;
}

static inline void sbpipe_lock(struct sbpipe_dev *dev)
{
	(void)dev;
}

static inline void sbpipe_unlock(struct sbpipe_dev *dev)
{
	(void)dev;
}
#else
static inline int sbpipe_lock_interruptible(struct sbpipe_dev *dev)
{
	return mutex_lock_interruptible(&dev->lock);
}

static inline void sbpipe_lock(struct sbpipe_dev *dev)
{
	mutex_lock(&dev->lock);
}

static inline void sbpipe_unlock(struct sbpipe_dev *dev)
{
	mutex_unlock(&dev->lock);
}
#endif

/*
 * Open the device, initialize stream semantics and update
 * the corresponding reader/writer counters.
 */
static int sbpipe_open(struct inode *inode, struct file *filp)
{
	struct sbpipe_dev *dev = container_of(inode->i_cdev, struct sbpipe_dev, cdev);
	int ret;

	ret = stream_open(inode, filp);
	if (ret)
		return ret;

	filp->private_data = dev;

	if (sbpipe_lock_interruptible(dev))
		return -ERESTARTSYS;

	if (filp->f_mode & FMODE_READ)
		dev->readers++;
	if (filp->f_mode & FMODE_WRITE)
		WRITE_ONCE(dev->writers, dev->writers + 1);

	sbpipe_unlock(dev);
	return 0;
}

/*
 * Release the device and update open counters.
 * Wake blocked readers when the last writer closes.
 */
static int sbpipe_release(struct inode *inode, struct file *filp)
{
	struct sbpipe_dev *dev = filp->private_data;
	bool wake_readers = false;

	(void)inode;

	sbpipe_lock(dev);
	if (filp->f_mode & FMODE_READ) {
		if (dev->readers > 0)
			dev->readers--;
	}
	if (filp->f_mode & FMODE_WRITE) {
		if (dev->writers > 0)
			WRITE_ONCE(dev->writers, dev->writers - 1);
		if (dev->writers == 0)
			wake_readers = true;
	}
	sbpipe_unlock(dev);

	if (wake_readers)
		wake_up_interruptible(&dev->read_wq);

	return 0;
}

/*
 * Read data from the circular buffer.
 * Supports blocking/non-blocking reads and EOF handling.
 * Preserves buffered data if copying to user space fails.
 */
static ssize_t sbpipe_read(struct file *filp, char __user *ubuf,
			   size_t len, loff_t *ppos)
{
	struct sbpipe_dev *dev = filp->private_data;
	size_t to_read;
	size_t first;
	size_t second;

	(void)ppos;

	if (len == 0)
		return 0;

	if (sbpipe_lock_interruptible(dev))
		return -ERESTARTSYS;

	while (dev->count == 0) {
		if (READ_ONCE(dev->writers) == 0) {
			sbpipe_unlock(dev);
			return 0;
		}
		if (filp->f_flags & O_NONBLOCK) {
			sbpipe_unlock(dev);
			return -EAGAIN;
		}
#ifndef SBPIPE_BUG_SLEEP_IN_LOCK
		sbpipe_unlock(dev);
#endif
		if (wait_event_interruptible(dev->read_wq,
					     READ_ONCE(dev->count) > 0 ||
					     READ_ONCE(dev->writers) == 0)) {
#ifdef SBPIPE_BUG_SLEEP_IN_LOCK
			sbpipe_unlock(dev);
#endif
			return -ERESTARTSYS;
		}
#ifndef SBPIPE_BUG_SLEEP_IN_LOCK
		if (sbpipe_lock_interruptible(dev))
			return -ERESTARTSYS;
#endif
	}

	to_read = min_t(size_t, len, dev->count);
	first = min_t(size_t, to_read, dev->capacity - dev->tail);
	second = to_read - first;

	/* Copy data before updating the read position. */
	if (copy_to_user(ubuf, dev->buf + dev->tail, first)) {
		sbpipe_unlock(dev);
		wake_up_interruptible(&dev->read_wq);
		return -EFAULT;
	}
	if (second > 0 && copy_to_user(ubuf + first, dev->buf, second)) {
		sbpipe_unlock(dev);
		wake_up_interruptible(&dev->read_wq);
		return -EFAULT;
	}

	dev->tail = (dev->tail + to_read) % dev->capacity;
	WRITE_ONCE(dev->count, dev->count - to_read);

	sbpipe_unlock(dev);
	wake_up_interruptible(&dev->write_wq);

	return (ssize_t)to_read;
}

/*
 * Write data into the circular buffer.
 * Writes up to 64 bytes are atomic when the entire request fits.
 * Larger writes may be partial. Supports blocking and O_NONBLOCK modes.
 */
static ssize_t sbpipe_write(struct file *filp, const char __user *ubuf,
			    size_t len, loff_t *ppos)
{
	struct sbpipe_dev *dev = filp->private_data;
	u8 stack_buf[SBPIPE_ATOMIC_MAX];
	u8 *heap_buf = NULL;
	u8 *kbuf;
	size_t need;
	size_t free_space;
	size_t to_write;
	size_t first;
	size_t second;
	ssize_t ret;

	(void)ppos;

	if (len == 0)
		return 0;

	if (len <= SBPIPE_ATOMIC_MAX) {
		kbuf = stack_buf;
	} else {
		size_t alloc_sz = min_t(size_t, len, dev->capacity);

		heap_buf = kvmalloc(alloc_sz, GFP_KERNEL);
		if (!heap_buf)
			return -ENOMEM;
		kbuf = heap_buf;
	}

	/* Atomic writes wait until the entire request fits. */
	need = (len <= SBPIPE_ATOMIC_MAX && len <= dev->capacity) ? len : 1;

	if (sbpipe_lock_interruptible(dev)) {
		ret = -ERESTARTSYS;
		goto out_free;
	}

	while ((dev->capacity - dev->count) < need) {
		if (filp->f_flags & O_NONBLOCK) {
			sbpipe_unlock(dev);
			ret = -EAGAIN;
			goto out_free;
		}
#ifndef SBPIPE_BUG_SLEEP_IN_LOCK
		sbpipe_unlock(dev);
#endif
		if (wait_event_interruptible(dev->write_wq,
					     (dev->capacity - READ_ONCE(dev->count)) >= need)) {
#ifdef SBPIPE_BUG_SLEEP_IN_LOCK
			sbpipe_unlock(dev);
#endif
			ret = -ERESTARTSYS;
			goto out_free;
		}
#ifndef SBPIPE_BUG_SLEEP_IN_LOCK
		if (sbpipe_lock_interruptible(dev)) {
			ret = -ERESTARTSYS;
			goto out_free;
		}
#endif
	}

	free_space = dev->capacity - dev->count;
	to_write = min_t(size_t, len, free_space);

	/* Stage user data before modifying the ring buffer. */
	if (copy_from_user(kbuf, ubuf, to_write)) {
		sbpipe_unlock(dev);
		ret = -EFAULT;
		goto out_free;
	}

	first = min_t(size_t, to_write, dev->capacity - dev->head);
	second = to_write - first;

	memcpy(dev->buf + dev->head, kbuf, first);
	if (second > 0)
		memcpy(dev->buf, kbuf + first, second);

	dev->head = (dev->head + to_write) % dev->capacity;
	WRITE_ONCE(dev->count, dev->count + to_write);

	sbpipe_unlock(dev);
	wake_up_interruptible(&dev->read_wq);
	ret = (ssize_t)to_write;

out_free:
	kvfree(heap_buf);
	return ret;
}

/*
 * Register read/write wait queues and report device readiness
 * through poll(), select() and epoll().
 */
static __poll_t sbpipe_poll(struct file *filp, poll_table *wait)
{
	struct sbpipe_dev *dev = filp->private_data;
	__poll_t mask = 0;

	poll_wait(filp, &dev->read_wq, wait);
	poll_wait(filp, &dev->write_wq, wait);

	sbpipe_lock(dev);
	if (dev->count > 0)
		mask |= EPOLLIN | EPOLLRDNORM;
	if ((dev->capacity - dev->count) > 0)
		mask |= EPOLLOUT | EPOLLWRNORM;
	if (dev->writers == 0 && (filp->f_mode & FMODE_READ))
		mask |= EPOLLHUP;
	sbpipe_unlock(dev);

	return mask;
}

/* Character device file operations. */
static const struct file_operations sbpipe_fops = {
	.owner   = THIS_MODULE,
	.open    = sbpipe_open,
	.release = sbpipe_release,
	.read    = sbpipe_read,
	.write   = sbpipe_write,
	.poll    = sbpipe_poll,
	/*
	 * No .llseek: stream_open() disables seeking.
	 * lseek() therefore returns -ESPIPE.
	 */
};

/*
 * Initialize the driver:
 * - Validate buffer capacity.
 * - Allocate device numbers and create the device class.
 * - Allocate buffers and register both devices.
 * - Clean up resources if initialization fails.
 */
static int __init sbpipe_init(void)
{
	int ret;
	int i;

	if (capacity == 0) {
		pr_err("sbpipe: capacity must be > 0\n");
		return -EINVAL;
	}

	ret = alloc_chrdev_region(&sbpipe_devt, 0, SBPIPE_NUM_DEVS, SBPIPE_DEV_NAME);
	if (ret < 0) {
		pr_err("sbpipe: alloc_chrdev_region failed: %d\n", ret);
		return ret;
	}

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 4, 0)
	sbpipe_class = class_create(SBPIPE_CLASS_NAME);
#else
	sbpipe_class = class_create(THIS_MODULE, SBPIPE_CLASS_NAME);
#endif
	if (IS_ERR(sbpipe_class)) {
		ret = PTR_ERR(sbpipe_class);
		pr_err("sbpipe: class_create failed: %d\n", ret);
		goto err_unreg_chrdev;
	}

	for (i = 0; i < SBPIPE_NUM_DEVS; i++) {
		struct sbpipe_dev *dev = &sbpipe_devs[i];
		dev_t devno = MKDEV(MAJOR(sbpipe_devt), MINOR(sbpipe_devt) + i);

		memset(dev, 0, sizeof(*dev));
		dev->capacity = capacity;
		dev->buf = kvzalloc(dev->capacity, GFP_KERNEL);
		if (!dev->buf) {
			ret = -ENOMEM;
			goto err_cleanup_devs;
		}

		mutex_init(&dev->lock);
		init_waitqueue_head(&dev->read_wq);
		init_waitqueue_head(&dev->write_wq);

		cdev_init(&dev->cdev, &sbpipe_fops);
		dev->cdev.owner = THIS_MODULE;
		ret = cdev_add(&dev->cdev, devno, 1);
		if (ret < 0) {
			pr_err("sbpipe: cdev_add %d failed: %d\n", i, ret);
			mutex_destroy(&dev->lock);
			kvfree(dev->buf);
			dev->buf = NULL;
			goto err_cleanup_devs;
		}

		dev->device = device_create(sbpipe_class, NULL, devno, NULL,
					    "%s%d", SBPIPE_DEV_NAME, i);
		if (IS_ERR(dev->device)) {
			ret = PTR_ERR(dev->device);
			pr_err("sbpipe: device_create %d failed: %d\n", i, ret);
			dev->device = NULL;
			cdev_del(&dev->cdev);
			mutex_destroy(&dev->lock);
			kvfree(dev->buf);
			dev->buf = NULL;
			goto err_cleanup_devs;
		}
	}

	pr_info("sbpipe: loaded (major=%d, devices=%d, capacity=%u)\n",
		MAJOR(sbpipe_devt), SBPIPE_NUM_DEVS, capacity);
	return 0;

err_cleanup_devs:
	while (--i >= 0) {
		struct sbpipe_dev *dev = &sbpipe_devs[i];
		dev_t devno = MKDEV(MAJOR(sbpipe_devt), MINOR(sbpipe_devt) + i);

		device_destroy(sbpipe_class, devno);
		cdev_del(&dev->cdev);
		mutex_destroy(&dev->lock);
		kvfree(dev->buf);
		dev->buf = NULL;
	}
	class_destroy(sbpipe_class);

err_unreg_chrdev:
	unregister_chrdev_region(sbpipe_devt, SBPIPE_NUM_DEVS);
	return ret;
}

/*
 * Remove both devices and release all allocated resources.
 */
static void __exit sbpipe_exit(void)
{
	int i;

	for (i = 0; i < SBPIPE_NUM_DEVS; i++) {
		struct sbpipe_dev *dev = &sbpipe_devs[i];
		dev_t devno = MKDEV(MAJOR(sbpipe_devt), MINOR(sbpipe_devt) + i);

		device_destroy(sbpipe_class, devno);
		cdev_del(&dev->cdev);
		mutex_destroy(&dev->lock);
		kvfree(dev->buf);
		dev->buf = NULL;
	}

	class_destroy(sbpipe_class);
	unregister_chrdev_region(sbpipe_devt, SBPIPE_NUM_DEVS);
	pr_info("sbpipe: unloaded cleanly\n");
}

module_init(sbpipe_init);
module_exit(sbpipe_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("23020878_QuachThanhTuan_UET");
MODULE_DESCRIPTION("Multi-producer multi-consumer pipe character driver (sbpipe)");

