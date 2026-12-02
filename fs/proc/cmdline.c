// SPDX-License-Identifier: GPL-2.0
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/string.h>
#include "internal.h"

static const char *proc_command_line;
static size_t proc_command_line_len;

static int cmdline_proc_show(struct seq_file *m, void *v)
{
	seq_puts(m, proc_command_line);
	seq_putc(m, '\n');
	return 0;
}

#ifdef CONFIG_PROC_CMDLINE_APPEND_ANDROID_FORCE_NORMAL_BOOT
static bool __init cmdline_has_param(const char *cmdline, const char *param)
{
	size_t len = strlen(param);
	const char *p = cmdline;

	while ((p = strstr(p, param))) {
		if ((p == cmdline || p[-1] == ' ') &&
		    (p[len] == '\0' || p[len] == ' ' || p[len] == '='))
			return true;
		p += len;
	}
	return false;
}

/*
 * Legacy A/B bootloaders pass skip_initramfs for a normal boot and leave it
 * out for recovery. Translate it into the flag Android's first-stage init
 * reads, so a recovery-as-boot image can still start recovery.
 */
static void __init proc_cmdline_append_force_normal_boot(void)
{
	char *cmdline;

	if (!cmdline_has_param(saved_command_line, "skip_initramfs") ||
	    cmdline_has_param(saved_command_line,
			      "androidboot.force_normal_boot"))
		return;

	cmdline = kasprintf(GFP_KERNEL, "%s androidboot.force_normal_boot=1",
			    saved_command_line);
	if (!cmdline)
		return;

	proc_command_line = cmdline;
	proc_command_line_len = strlen(cmdline);
}
#else
static inline void proc_cmdline_append_force_normal_boot(void) { }
#endif

static int __init proc_cmdline_init(void)
{
	struct proc_dir_entry *pde;

	proc_command_line = saved_command_line;
	proc_command_line_len = saved_command_line_len;
	proc_cmdline_append_force_normal_boot();

	pde = proc_create_single("cmdline", 0, NULL, cmdline_proc_show);
	pde_make_permanent(pde);
	pde->size = proc_command_line_len + 1;
	return 0;
}
fs_initcall(proc_cmdline_init);
