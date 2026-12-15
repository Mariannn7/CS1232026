// SPDX-License-Identifier: GPL-2.0
/*
 * lab13_ring — драйвер символьного пристрою для ЛР 13.
 */
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/poll.h>
#include <linux/sched/signal.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/wait.h>

#include "lab13_ioctl.h"

#define LAB13_NAME      "lab13"
#define LAB13_MAXDEVS   4
#define LAB13_MINBUF    16
#define LAB13_MAXBUF    (1 << 20)

static int ndevs = 2;
module_param(ndevs, int, 0444);
MODULE_PARM_DESC(ndevs, "скільки пристроїв /dev/lab13-N створити (1..4)");

static unsigned int bufsize = 4096;
module_param(bufsize, uint, 0444);
MODULE_PARM_DESC(bufsize, "початковий розмір кільцевого буфера в байтах (16..1048576)");

struct lab13_dev {
        struct cdev cdev;
        struct device *dev;
        struct mutex lock;
        wait_queue_head_t readq;
        wait_queue_head_t writeq;
        char *buf;
        size_t size;
        size_t head;
        size_t tail;
        size_t used;
        struct lab13_stats st;
};

static dev_t lab13_devt;
static struct lab13_dev *lab13_devs;

/* ───────────────────────── кільцевий буфер ───────────────────────── */

static size_t ring_read_span(const struct lab13_dev *d)
{
        return min(d->used, d->size - d->tail);
}

static size_t ring_write_span(const struct lab13_dev *d)
{
        return min(d->size - d->used, d->size - d->head);
}

static void ring_consume(struct lab13_dev *d, size_t n)
{
        d->tail = (d->tail + n) % d->size;
        d->used -= n;
}

static void ring_produce(struct lab13_dev *d, size_t n)
{
        d->head = (d->head + n) % d->size;
        d->used += n;
}

/* ───────────────────────── відкриття і закриття ───────────────────────── */

static int lab13_open(struct inode *inode, struct file *f)
{
        struct lab13_dev *d = container_of(inode->i_cdev, struct lab13_dev, cdev);

        f->private_data = d;

        mutex_lock(&d->lock);
        d->st.opens++;
        mutex_unlock(&d->lock);

        return stream_open(inode, f);
}

static int lab13_release(struct inode *inode, struct file *f)
{
        struct lab13_dev *d = f->private_data;

        mutex_lock(&d->lock);
        d->st.opens--;
        mutex_unlock(&d->lock);

        return 0;
}

/* ───────────────────────── читання і запис ───────────────────────── */

static ssize_t lab13_read(struct file *f, char __user *ubuf, size_t count, loff_t *ppos)
{
        struct lab13_dev *d = f->private_data;
        size_t done = 0;

        if (count == 0)
                return 0;

        if (mutex_lock_interruptible(&d->lock))
                return -ERESTARTSYS;

        while (d->used == 0) {
                if (f->f_flags & O_NONBLOCK) {
                        mutex_unlock(&d->lock);
                        return -EAGAIN;
                }
                d->st.reads_blocked++;
                mutex_unlock(&d->lock);

                if (wait_event_interruptible(d->readq, READ_ONCE(d->used) > 0))
                        return -ERESTARTSYS;

                if (mutex_lock_interruptible(&d->lock))
                        return -ERESTARTSYS;
        }

        while (done < count && d->used > 0) {
                size_t chunk = min(count - done, ring_read_span(d));
                unsigned long not_copied = copy_to_user(ubuf + done, d->buf + d->tail, chunk);
                size_t copied = chunk - not_copied;

                if (copied > 0) {
                        ring_consume(d, copied);
                        done += copied;
                }
                if (not_copied != 0)
                        break;
        }

        d->st.bytes_read += done;
        mutex_unlock(&d->lock);

        if (done == 0)
                return -EFAULT;

        wake_up_interruptible(&d->writeq);
        return done;
}

static ssize_t lab13_write(struct file *f, const char __user *ubuf, size_t count,
                           loff_t *ppos)
{
        struct lab13_dev *d = f->private_data;
        size_t done = 0;

        if (count == 0)
                return 0;

        if (mutex_lock_interruptible(&d->lock))
                return -ERESTARTSYS;

        while (d->used == d->size) {
                if (f->f_flags & O_NONBLOCK) {
                        mutex_unlock(&d->lock);
                        return -EAGAIN;
                }
                d->st.writes_blocked++;
                mutex_unlock(&d->lock);

                if (wait_event_interruptible(d->writeq,
                                             READ_ONCE(d->used) < READ_ONCE(d->size)))
                        return -ERESTARTSYS;

                if (mutex_lock_interruptible(&d->lock))
                        return -ERESTARTSYS;
        }

        while (done < count && d->used < d->size) {
                size_t chunk = min(count - done, ring_write_span(d));
                unsigned long not_copied = copy_from_user(d->buf + d->head, ubuf + done, chunk);
                size_t copied = chunk - not_copied;

                if (copied > 0) {
                        ring_produce(d, copied);
                        done += copied;
                }
                if (not_copied != 0)
                        break;
        }

        d->st.bytes_written += done;
        mutex_unlock(&d->lock);

        if (done == 0)
                return -EFAULT;

        wake_up_interruptible(&d->readq);
        return done;
}

/* ───────────────────────── poll ───────────────────────── */

static __poll_t lab13_poll(struct file *f, poll_table *pt)
{
        struct lab13_dev *d = f->private_data;
        __poll_t mask = 0;

        poll_wait(f, &d->readq, pt);
        poll_wait(f, &d->writeq, pt);

        mutex_lock(&d->lock);
        if (d->used > 0)
                mask |= EPOLLIN | EPOLLRDNORM;
        if (d->used < d->size)
                mask |= EPOLLOUT | EPOLLWRNORM;
        mutex_unlock(&d->lock);

        return mask;
}

/* ───────────────────────── ioctl ───────────────────────── */

static long lab13_ioctl(struct file *f, unsigned int cmd, unsigned long arg)
{
        struct lab13_dev *d = f->private_data;
        void __user *uarg = (void __user *)arg;

        switch (cmd) {
        case LAB13_IOC_CLEAR:
                mutex_lock(&d->lock);
                d->head = d->tail = d->used = 0;
                mutex_unlock(&d->lock);
                wake_up_interruptible(&d->writeq);
                return 0;

        case LAB13_IOC_GET_STATS: {
                struct lab13_stats st;

                mutex_lock(&d->lock);
                st = d->st;
                st.used = d->used;
                st.size = d->size;
                st.minor = MINOR(d->cdev.dev);
                mutex_unlock(&d->lock);

                if (copy_to_user(uarg, &st, sizeof(st)))
                        return -EFAULT;
                return 0;
        }

        case LAB13_IOC_RESIZE: {
                __u32 new_size;
                char *new_buf, *old_buf;

                if (get_user(new_size, (__u32 __user *)uarg))
                        return -EFAULT;
                if (new_size < LAB13_MINBUF || new_size > LAB13_MAXBUF)
                        return -EINVAL;

                new_buf = kmalloc(new_size, GFP_KERNEL);
                if (!new_buf)
                        return -ENOMEM;

                mutex_lock(&d->lock);
                if (d->used != 0) {
                        mutex_unlock(&d->lock);
                        kfree(new_buf);
                        return -EBUSY;
                }
                old_buf = d->buf;
                d->buf = new_buf;
                d->size = new_size;
                d->head = 0;
                d->tail = 0;
                mutex_unlock(&d->lock);

                kfree(old_buf);
                wake_up_interruptible(&d->writeq);
                return 0;
        }

        default:
                return -ENOTTY;
        }
}

static const struct file_operations lab13_fops = {
        .owner          = THIS_MODULE,
        .open           = lab13_open,
        .release        = lab13_release,
        .read           = lab13_read,
        .write          = lab13_write,
        .poll           = lab13_poll,
        .unlocked_ioctl = lab13_ioctl,
};

/* ───────────────────────── модель пристроїв і sysfs ───────────────────────── */

static ssize_t used_show(struct device *dev, struct device_attribute *attr, char *out)
{
        struct lab13_dev *d = dev_get_drvdata(dev);
        size_t used;

        mutex_lock(&d->lock);
        used = d->used;
        mutex_unlock(&d->lock);
        return sysfs_emit(out, "%zu\n", used);
}
static DEVICE_ATTR_RO(used);

static ssize_t size_show(struct device *dev, struct device_attribute *attr, char *out)
{
        struct lab13_dev *d = dev_get_drvdata(dev);
        size_t size;

        mutex_lock(&d->lock);
        size = d->size;
        mutex_unlock(&d->lock);
        return sysfs_emit(out, "%zu\n", size);
}
static DEVICE_ATTR_RO(size);

static struct attribute *lab13_attrs[] = {
        &dev_attr_used.attr,
        &dev_attr_size.attr,
        NULL,
};
ATTRIBUTE_GROUPS(lab13);

static char *lab13_devnode(const struct device *dev, umode_t *mode)
{
        if (mode)
                *mode = 0666;
        return NULL;
}

static const struct class lab13_class = {
        .name           = LAB13_NAME,
        .dev_groups     = lab13_groups,
        .devnode        = lab13_devnode,
};

/* ───────────────────────── реєстрація ───────────────────────── */

static int lab13_dev_setup(struct lab13_dev *d, int i)
{
        dev_t devno = MKDEV(MAJOR(lab13_devt), i);
        int err;

        d->buf = kmalloc(bufsize, GFP_KERNEL);
        if (!d->buf)
                return -ENOMEM;

        d->size = bufsize;
        d->head = 0;
        d->tail = 0;
        d->used = 0;

        mutex_init(&d->lock);
        init_waitqueue_head(&d->readq);
        init_waitqueue_head(&d->writeq);

        cdev_init(&d->cdev, &lab13_fops);
        d->cdev.owner = THIS_MODULE;
        err = cdev_add(&d->cdev, devno, 1);
        if (err)
                goto err_free_buf;

        d->dev = device_create(&lab13_class, NULL, devno, d, LAB13_NAME "-%d", i);
        if (IS_ERR(d->dev)) {
                err = PTR_ERR(d->dev);
                goto err_cdev_del;
        }

        return 0;

err_cdev_del:
        cdev_del(&d->cdev);
err_free_buf:
        kfree(d->buf);
        return err;
}

static void lab13_dev_teardown(struct lab13_dev *d)
{
        device_destroy(&lab13_class, d->cdev.dev);
        cdev_del(&d->cdev);
        kfree(d->buf);
}

static int __init lab13_init(void)
{
        int err = 0, i = 0;

        if (ndevs < 1 || ndevs > LAB13_MAXDEVS || bufsize < LAB13_MINBUF ||
            bufsize > LAB13_MAXBUF)
                return -EINVAL;

        err = alloc_chrdev_region(&lab13_devt, 0, ndevs, LAB13_NAME);
        if (err)
                return err;

        err = class_register(&lab13_class);
        if (err)
                goto err_unregister_chrdev;

        lab13_devs = kcalloc(ndevs, sizeof(*lab13_devs), GFP_KERNEL);
        if (!lab13_devs) {
                err = -ENOMEM;
                goto err_class_unregister;
        }

        for (i = 0; i < ndevs; i++) {
                err = lab13_dev_setup(&lab13_devs[i], i);
                if (err)
                        goto err_teardown_devs;
        }

        pr_info("lab13_ring: major=%d ndevs=%d bufsize=%u\n",
                MAJOR(lab13_devt), ndevs, bufsize);
        return 0;

err_teardown_devs:
        while (--i >= 0)
                lab13_dev_teardown(&lab13_devs[i]);
        kfree(lab13_devs);
err_class_unregister:
        class_unregister(&lab13_class);
err_unregister_chrdev:
        unregister_chrdev_region(lab13_devt, ndevs);
        return err;
}

static void __exit lab13_exit(void)
{
        int i;

        for (i = ndevs - 1; i >= 0; i--)
                lab13_dev_teardown(&lab13_devs[i]);
        kfree(lab13_devs);
        class_unregister(&lab13_class);
        unregister_chrdev_region(lab13_devt, ndevs);
        pr_info("lab13_ring: unloaded\n");
}

module_init(lab13_init);
module_exit(lab13_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("SPZ course, specialty 123");
MODULE_DESCRIPTION("LAB13: ring-buffer character device");
