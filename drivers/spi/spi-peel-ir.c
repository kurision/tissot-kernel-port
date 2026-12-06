// SPDX-License-Identifier: GPL-2.0-only
/*
 * Peel IR transmitter interface used by the Xiaomi MSM8953 consumer IR HAL.
 * The wire format follows the downstream Peel Technologies/Xiaomi driver.
 */

#include <linux/compat.h>
#include <linux/fs.h>
#include <linux/kref.h>
#include <linux/miscdevice.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/regulator/consumer.h>
#include <linux/slab.h>
#include <linux/spi/spi.h>
#include <linux/uaccess.h>
#include <linux/vmalloc.h>

#define PEEL_IR_WRITE		_IOW('k', 2, __u8)
#define PEEL_IR_READ_IDS	_IOR('k', 4, __u8)
#define PEEL_IR_BUFFER_SIZE	(150 * SZ_4K)

/* The ioctl encodes a byte, but the vendor ABI passes this fixed-size record. */
struct peel_ir_transfer {
	__u64 tx_buf;
	__u64 rx_buf;
	__u32 len;
	__u32 speed_hz;
	__u16 delay_usecs;
	__u8 bits_per_word;
	__u8 cs_change;
	__u32 reserved;
};

static_assert(sizeof(struct peel_ir_transfer) == 32);

struct peel_ir {
	struct miscdevice misc;
	struct spi_device *spi;
	struct regulator *supply;
	struct mutex lock;
	struct kref ref;
	bool powered;
};

struct peel_ir_file {
	struct peel_ir *ir;
	void *mapping;
	size_t mapped_size;
};

static void peel_ir_free(struct kref *ref)
{
	struct peel_ir *ir = container_of(ref, struct peel_ir, ref);

	kfree(ir);
}

static int peel_ir_open(struct inode *inode, struct file *file)
{
	struct miscdevice *misc = file->private_data;
	struct peel_ir *ir = container_of(misc, struct peel_ir, misc);
	struct peel_ir_file *context;

	context = kzalloc(sizeof(*context), GFP_KERNEL);
	if (!context)
		return -ENOMEM;

	kref_get(&ir->ref);
	context->ir = ir;
	file->private_data = context;
	return nonseekable_open(inode, file);
}

static int peel_ir_release(struct inode *inode, struct file *file)
{
	struct peel_ir_file *context = file->private_data;

	vfree(context->mapping);
	kref_put(&context->ir->ref, peel_ir_free);
	kfree(context);
	return 0;
}

static int peel_ir_mmap(struct file *file, struct vm_area_struct *vma)
{
	struct peel_ir_file *context = file->private_data;
	size_t size = vma->vm_end - vma->vm_start;
	int ret;

	if (vma->vm_pgoff || size > PAGE_ALIGN(PEEL_IR_BUFFER_SIZE) ||
	    !(vma->vm_flags & VM_SHARED))
		return -EINVAL;

	guard(mutex)(&context->ir->lock);
	if (!context->ir->spi)
		return -ESHUTDOWN;

	if (!context->mapping) {
		context->mapping = vmalloc_user(size);
		if (!context->mapping)
			return -ENOMEM;
		context->mapped_size = size;
	}
	if (size > context->mapped_size)
		return -EINVAL;

	ret = remap_vmalloc_range(vma, context->mapping, 0);
	return ret;
}

static int peel_ir_transmit(struct peel_ir_file *context, void __user *arg)
{
	struct peel_ir *ir = context->ir;
	struct peel_ir_transfer request;
	struct spi_transfer transfer = {};
	unsigned int word_bytes;
	void *payload;
	int ret, disable;

	if (copy_from_user(&request, arg, sizeof(request)))
		return -EFAULT;

	guard(mutex)(&ir->lock);
	if (!ir->spi)
		return -ESHUTDOWN;

	if (!request.len || request.len > PEEL_IR_BUFFER_SIZE ||
	    request.len > spi_max_transfer_size(ir->spi))
		return -EMSGSIZE;

	transfer.bits_per_word = request.bits_per_word ?: ir->spi->bits_per_word;
	if (!spi_is_bpw_supported(ir->spi, transfer.bits_per_word))
		return -EINVAL;
	word_bytes = transfer.bits_per_word <= 8 ? 1 :
		     transfer.bits_per_word <= 16 ? 2 : 4;
	if (request.len % word_bytes)
		return -EINVAL;

	if (request.tx_buf) {
		payload = memdup_user(u64_to_user_ptr(request.tx_buf), request.len);
		if (IS_ERR(payload))
			return PTR_ERR(payload);
	} else {
		if (!context->mapping || request.len > context->mapped_size)
			return -EINVAL;
		payload = kmemdup(context->mapping, request.len, GFP_KERNEL);
		if (!payload)
			return -ENOMEM;
	}

	transfer.len = request.len;
	transfer.tx_buf = payload;

	if (!ir->powered) {
		ret = regulator_enable(ir->supply);
		if (ret)
			goto free_payload;
		ir->powered = true;
	}
	ret = spi_sync_transfer(ir->spi, &transfer, 1);
	disable = regulator_disable(ir->supply);
	if (!disable)
		ir->powered = false;
	if (!ret)
		ret = disable;
free_payload:
	kfree(payload);
	return ret;
}

static long peel_ir_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	static const __u32 ids[] = { 0xad1a4100, 0x03c03d40, 0xb5300000 };
	struct peel_ir_file *context = file->private_data;
	void __user *address = (void __user *)arg;

	switch (cmd) {
	case PEEL_IR_WRITE:
		return peel_ir_transmit(context, address);
	case PEEL_IR_READ_IDS:
		return copy_to_user(address, ids, sizeof(ids)) ? -EFAULT : 0;
	default:
		return -ENOTTY;
	}
}

static const struct file_operations peel_ir_fops = {
	.owner = THIS_MODULE,
	.open = peel_ir_open,
	.release = peel_ir_release,
	.mmap = peel_ir_mmap,
	.unlocked_ioctl = peel_ir_ioctl,
	.compat_ioctl = compat_ptr_ioctl,
};

static int peel_ir_probe(struct spi_device *spi)
{
	struct peel_ir *ir;
	int ret;

	ir = kzalloc(sizeof(*ir), GFP_KERNEL);
	if (!ir)
		return -ENOMEM;

	kref_init(&ir->ref);
	mutex_init(&ir->lock);
	ir->spi = spi;

	ir->supply = devm_regulator_get_optional(&spi->dev, "vdd");
	if (IS_ERR(ir->supply)) {
		ret = dev_err_probe(&spi->dev, PTR_ERR(ir->supply), "IR supply unavailable\n");
		goto free_ir;
	}

	spi->bits_per_word = 32;
	ret = spi_setup(spi);
	if (ret)
		goto free_ir;

	ir->misc.minor = MISC_DYNAMIC_MINOR;
	ir->misc.name = "peel_ir";
	ir->misc.fops = &peel_ir_fops;
	ir->misc.parent = &spi->dev;
	ret = misc_register(&ir->misc);
	if (ret)
		goto free_ir;

	spi_set_drvdata(spi, ir);
	return 0;

free_ir:
	kref_put(&ir->ref, peel_ir_free);
	return ret;
}

static void peel_ir_remove(struct spi_device *spi)
{
	struct peel_ir *ir = spi_get_drvdata(spi);

	misc_deregister(&ir->misc);
	mutex_lock(&ir->lock);
	ir->spi = NULL;
	if (ir->powered)
		regulator_disable(ir->supply);
	mutex_unlock(&ir->lock);
	kref_put(&ir->ref, peel_ir_free);
}

static const struct of_device_id peel_ir_of_match[] = {
	{ .compatible = "peel_ir" },
	{ }
};
MODULE_DEVICE_TABLE(of, peel_ir_of_match);

static struct spi_driver peel_ir_driver = {
	.probe = peel_ir_probe,
	.remove = peel_ir_remove,
	.driver = {
		.name = "peel-ir",
		.of_match_table = peel_ir_of_match,
	},
};
module_spi_driver(peel_ir_driver);

MODULE_DESCRIPTION("Peel IR SPI transmitter for Xiaomi MSM8953");
MODULE_LICENSE("GPL");
