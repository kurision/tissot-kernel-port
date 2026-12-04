# MDSS first-unblank soft lockup recurs on 6.18 (v1.2.9-mpm-test)

**Date:** 2026-11-17 · **Kernel:** `6.18.63-4k-g76966c0401e7` (CI release
`v1.2.9-mpm-test`) · **Evidence:** `porting/artifacts/evidence/2026-11-17-mdss-unblank-softlockup/`
(local, gitignored) · **Prior incident:** 6.12 port, 2026-10-21,
`porting/findings/2026-10-21-display-deadlock-boot-failure.md` in the backup
mirror (`ack-kgsl-history-backup-20261026.git`, commits `0ac2ce8d8`,
`38d78b9bb`, `dbc820c8c`); raw pstore in
`../ack-kgsl/porting/artifacts/snapshot60/logs-2026-10-21/display-panic/`.

## What the user saw

First boot after flashing: power key, double-tap-to-wake and fingerprint did
nothing; the phone later rebooted by itself and came up normally.

## What the kernel recorded

`ro.boot.bootreason` = `kernel_panic,oomdlockup:_hung_tasks` on the following
boot. pstore of the failed boot (`console-prev.txt`):

| t (s) | event |
|---|---|
| 41.590 | `mdss_fb_open: mdssfb_80000 by android.hardwar pid=786` (first unblank) |
| 51.591 | `rcu_preempt self-detected stall on CPU` 0, pc `_raw_spin_unlock_irqrestore+0x1c`, lr `mdss_mdp_irq_enable+0xf8` |
| 76.047 | `soft lockup - CPU#0 stuck for 33s! [android.hardwar:786]`, same pc/lr, `softlockup_panic=1` panics |
| 140.36 | emergency restart (`panic=60`) |

Call path: `mdss_fb_open` → `mdss_fb_blank_unblank` → `mdss_mdp_overlay_on` →
`mdss_mdp_overlay_kickoff` → `mdss_mdp_display_commit` →
`mdss_mdp_video_display` → `video_vsync_irq_enable` → `mdss_mdp_irq_enable`.

The good boot that followed opened fb0 at 44.97 s and logged the CAF DSI
error handler (`mdss_dsi_fifo_status` / `ack_err_status` / `timeout_status`)
46 ms later. The failed boot logs no DSI error handler at all after fb open.
That is not a discriminator: the run618-78 RAM boot (good, fb open at
24.19 s) logs no DSI error handler either.

## New facts beyond the 2026-10-21 finding

1. **Exact instruction.** From the release `Image.gz-dtb` (functions located
   by masked byte match against a local vmlinux; dumps in `unlock.bin`,
   `irqen.bin`): `+0x1c` is the instruction after `msr daif, x1`; the
   `stlrb` lock release at `+0x10` is done. `lr` `+0xf8` is the return from
   the unlock: both `writel_relaxed()` calls and `mdss_util->enable_irq()`
   had returned. Saved `x1` (DAIF) is 0, so IRQs were unmasked.
2. **No forward progress in task context.** The full register dump (x0-x29,
   sp, pstate) at 51.59 s and at 76.05 s is identical. CPU0 did not execute
   the next instruction (`mrs x8, tpidrro_el0`) for at least 24.5 s, while it
   did service its own scheduler tick and watchdog hrtimer.
3. **Same in October.** The 2026-10-21 6.12 record also has identical
   registers between its RCU stall (59.66 s) and soft lockup (84.04 s), same
   pc `+0x1c`.
4. **Not a Linux-visible IRQ storm.** `CONFIG_IRQ_TIME_ACCOUNTING=y` and live
   (`/proc/stat` irq column non-zero; arch timer 19.2 MHz ≥ 1 MHz in
   `kernel/time/sched_clock.c`). Utilization: 100% system, 0% hardirq,
   0% softirq for all five samples; `SOFTLOCKUP_DETECTOR_INTR_STORM=y`
   printed nothing.
5. **Not caused by v1.2.9.** The only change since v1.2.8 is the SPMI haptics
   driver. `mdss_mdp.c` and `mdss_mdp_intf_video.c` are unchanged since the
   6.18 carry (`307af7017b00`).

## What this rules out, and what is left (unverified)

* Reading A of 2026-10-21 (lock held by CPU0) – CPU0 had already released
  `mdp_lock`.
* Reading B (interrupt storm on CPU0 seen by Linux) – contradicted by the
  live irqtime figures.
* A software loop – there is no loop in `mdss_mdp_irq_enable` and CPU0's
  registers do not change.

Left: CPU0 loses its time somewhere Linux does not account – a higher
exception level (QHEE at EL2, TZ at EL3, e.g. a secure/xPU interrupt or a
stage-2 trap repeatedly taken at the IRQ-unmask point) or a core/bus stall
that still lets the timer IRQ in. Unverified; nothing here measures it.

## Next measurements

* `softlockup_all_cpu_backtrace=1` on the command line: where CPUs 1-7 are,
  in particular whether any is in `mdss_irq_handler` / `mdss_dsi_isr`.
  Added to the built-in `CONFIG_CMDLINE` (uncommitted); run618-78 RAM-booted
  2026-11-17 22:31, `/proc/sys/kernel/softlockup_all_cpu_backtrace` = 1,
  boot completed, display unblank at 24.19 s normal. Flashed to `boot_a`
  22:36 (partition sha256 = `boot-run618-78.img` `66d0c9ab…`); previous
  v1.2.9 `boot_a` saved as
  `porting/artifacts/snapshot60/boot_a-backup-v1.2.9-20261117.img`
  (sha256 `44e79467…`). Waiting for a recurrence.
* If adb is up during the ~100 s window: `/proc/interrupts` twice, a few
  seconds apart (MDSS = Linux IRQ 83, GIC SPI 104), and
  `echo l > /proc/sysrq-trigger`.
* TZ diag log to test the EL3 reading: not available – no tzdbg driver in
  `kernel.config`, no `/sys/kernel/debug/tzdbg` on the device. Would need
  the CAF `tz_log` driver ported.
* `kernel.softlockup_all_cpu_backtrace` is 0 at runtime; a sysctl set from
  userspace comes too late for a 41 s hang, so it has to be on the command
  line.

## Third occurrence, run618-80 RAM boot, with all-CPU backtrace (2026-11-17 ~23:30)

Evidence: `porting/artifacts/evidence/2026-11-17-run618-80-panic/` (pstore).
Same signature: `mdss_fb_open` at 28.20 s, RCU stall 38.20 s, soft lockup
64.05 s, pc `_raw_spin_unlock_irqrestore+0x1c`, lr `mdss_mdp_irq_enable+0xf8`.

`softlockup_all_cpu_backtrace=1` worked (NMI backtrace CPUs 1-7): every other
CPU is idle, pc `arch_local_irq_enable+0x8`, lr `cpuidle_enter_state+0x150`.
None is in `mdss_irq_handler`, `mdss_dsi_isr` or holding a lock. CPU0 is stuck
alone with no Linux-visible contender; fits the EL2/EL3 reading, still
unverified. Third hit in ~6 boots today: run618-78 good, v1.2.9 bad, run618-79
good, run618-80 bad.

## Fourth occurrence, run618-80 second RAM boot: at MDSS probe, not unblank

Evidence: `porting/artifacts/evidence/2026-11-17-run618-80-panic-2/`.

```
 9.723 mdss_mdp_probe ... 'vbif_nrt_phys' not found       # last line before
19.720 rcu self-detected stall CPU0, kworker deferred_probe_work_func
       pc _raw_spin_unlock_irqrestore+0x1c, lr __setup_irq+0x5e8
       <- request_threaded_irq <- devm_request_threaded_irq <- mdss_mdp_probe+0x350
44.052 soft lockup 34 s, 100% system / 0% hardirq / 0% softirq, panic
```

Same freeze signature, different caller. Common point of all four hangs:
the MDSS SPI (GIC SPI 72, Linux IRQ 83/85, level-high) has just been
enabled at the GIC — by `__setup_irq` in probe (the donor-style
`devm_request_irq()` + `disable_irq()` leaves it enabled in between) or by
`mdss_util->enable_irq()` in `mdss_mdp_irq_enable()` on unblank — and CPU0
then unmasks IRQ/FIQ and never executes the next instruction.

Still contradicts a Linux-visible storm: hardirq % comes from
`kcpustat CPUTIME_IRQ` (kernel/watchdog.c update_cpustat), fed by
irqtime at every irq_exit; irqtime is live (`/proc/stat` irq column > 0).
`mdss_irq_handler()` returns IRQ_HANDLED without clearing anything when
`mdss_get_irq_enable_state()` is false, which on a level line would storm —
but a storm would be accounted as hardirq. So the interrupt that keeps
CPU0 busy is likely not taken at EL1 (EL3 FIQ path?), unverified.

On a good boot the MDSS IRQ fires normally (18229 on CPU0 by 2 min);
affinity is later moved to CPU4 by userspace.

Next: TZ log (tz_log port in progress), then a diag build that logs GIC
pending state of SPI 72 and MDSS_REG_HW_INTR_STATUS right before each
enable, and requests the IRQ with IRQF_NO_AUTOEN.

## TZ diag log (run618-81, tz_log port), first read on a good boot

Evidence: `porting/artifacts/evidence/2026-11-17-tzlog-first-read/`.
IMEM cookie 0x08600720 -> diag area 0x866fb000, 8 KB, magic 0x747a6461,
readable from NS. Log feature 0x1001000, diag feature 0x400000.

TZ-owned interrupts (TZ interrupt table): XPU 0xe3/0xe4, WDOG 0x24/0xd5,
SGI 0xe/0xf, CPU wake 0x8, RPM 0x10d/0xce, eMMC ICE 0x159, VMIDMT
0xe6-0xe9, APPS SMMU 0x46/0x49/0x70, GPU SMMU 0x4a/0x4b. **MDSS (GIC 104 =
0x68) is not TZ-owned.** At 77 s uptime all counts 0 except 0xd5 (1 each on
CPU3, CPU5). Ring log empty.

So the "MDSS IRQ handled at EL3" reading is less likely; an SMMU-fault
storm (0x46/0x70) caused by MDP fetch remains testable. Capturing live: a
poller writes non-zero TZ counts and the MDSS row of /proc/interrupts to
/dev/kmsg every 2 s, so a hang after adbd is up lands in pstore.

## CAUSE FOUND (probe case): MDSS level-IRQ storm — earlier "not an IRQ storm" was WRONG

Evidence: `porting/artifacts/evidence/2026-11-18-run618-81-panic/` (run618-81,
hunt attempt 4, hang at MDSS probe 6.88 s, before adbd):

```
44.050 soft lockup 38 s; utilization hardirq 0%,0%,38%,0%,100%
44.051 CPU#0 Detect HardIRQ Time exceeds 50%. Most frequent HardIRQs:
       #1: 10898033 irq#74          <- MDSS, the IRQ being requested
44.051 pc __do_softirq <- irq_exit_rcu <- el1_interrupt
       <- _raw_spin_unlock_irqrestore <- __setup_irq <- mdss_mdp_probe+0x350
```

The per-4s hardirq % in the soft-lockup report is not reliable here (earlier
records showed 0% throughout); the storm detector's direct count is. The
"0% hardirq, so not Linux-visible" conclusion of 2026-11-17 and 2026-10-21
is retracted.

Mechanism (source-confirmed for probe):
1. `devm_request_irq(MDSS, flags 0)` enables the level-high line at the GIC.
2. `mdss_irq_handler()` returns IRQ_HANDLED without touching hardware while
   `mdss_get_irq_enable_state()` is false (irq_ena only set by
   mdss_enable_irq()).
3. Line still asserted (left pending by the bootloader splash, presumably)
   -> retaken on every instruction; `disable_irq()` on the next line of probe
   never runs. IRQ_HANDLED defeats the spurious-IRQ ("nobody cared") guard.

Fix (run618-82): request with IRQF_NO_AUTOEN, drop the probe disable_irq()
(same pattern as f58ed74b1f6f / 6d6780d72bbb for camera). Disable depth
unchanged (1).

Unblank case (pc in mdss_mdp_irq_enable unlock): same signature, source not
yet known. Candidate: `mdss_mdp_isr()` also returns IRQ_HANDLED without
clearing when `!mdata->clk_ena`. run618-82 carries a LOCAL diagnostic (not
for commit): >20000 MDSS handler entries within 100 ms logs irq_ena, clk_ena,
HW_INTR_STATUS, MDP INTR_EN/STATUS and disables the line.
