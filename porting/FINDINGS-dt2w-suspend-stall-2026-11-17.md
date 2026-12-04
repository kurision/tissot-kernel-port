# Wake ignored for ~15 s: system suspend stuck behind the touch gesture read

**Date:** 2026-11-17 · **Kernel:** run618-78 (`6.18.63-4k-12346-g76966c0401e7-dirty`,
flashed) · **Evidence:** `porting/artifacts/evidence/2026-11-17-dt2w-suspend-stall/`
(local, gitignored) · **Related:** commit `4ffc5d7d7a90` ("hold the gesture IRQ
handler across system sleep"), whose message already records an unexplained
`Unable to read gesture: -110` after a fingerprint wake on v1.2.6.

## Symptom

User: several unlock attempts (power key, double tap, fingerprint) before the
screen came on, about 22:41. Not a panic: same boot, pstore empty.

## Kernel record (dmesg.txt:7386-7420)

```
266.100  pm_system_irq_wakeup: 44 triggered edt-ft5406     # double tap wakes s2idle
266.147  Resume caused by IRQ 44 ... PM: suspend exit       # no screen on, no KEY_WAKEUP seen
266.249  PM: suspend entry (s2idle)
266.419  printk: Suspending console(s)                      # dpm_suspend_start() begins
         ... 14.9 s of running time, nothing logged ...
281.318  edt_ft5x06 1-0038: Unable to read gesture: -110
281.319  Pending Wakeup Sources: event1 fp_wakelock          # event1 = pm8941_pwrkey
281.319  Some devices failed to suspend, or early wake event detected
281.351  PM: suspend exit
```

logcat is silent 22:41:28-22:41:36 (userspace frozen); the screen comes on at
22:41:36.87 (`screen_toggled: 1`), so 281.3 s = 22:41:36.

dmesg time stops in s2idle; in every other cycle of this boot the stretch
from "Suspending console" to resume is 60-250 ms. Here it is 14.9 s, and the
abort comes from `dpm_suspend_start()` (`kernel/power/suspend.c:536-538`), i.e.
the device suspend phase, not s2idle. The power key and fingerprint presses
were registered as wakeup events but could not abort the suspend until the
blocked phase returned.

## Reading (unverified)

The gesture error is printed 0.6 ms before the abort. `edt_ft5x06_ts_suspend()`
calls `disable_irq()` while gesture mode is armed (added by `4ffc5d7d7a90`,
in v1.2.7 and later). `disable_irq()` waits for a running threaded handler; if
the ISR's gesture `regmap_read()` is stuck on the QUP adapter, the whole
device-suspend phase waits with it, and wake presses are ignored meanwhile.

Not explained: one `i2c_transfer()` on i2c-qup times out after
`TOUT_MIN` (2 s) + transfer time (`drivers/i2c/busses/i2c-qup.c:1923`), and the
ft5x06 path uses plain regmap-i2c with no retries, so a single failed read
does not account for 15 s. The stall could be elsewhere in device suspend.

## Measurement armed

DPM watchdog is built (`CONFIG_DPM_WATCHDOG=y`, warn 10 s, panic 25 s) but off
by default (`CONFIG_DPM_WATCHDOG_ENABLED` not set). Enabled at runtime
2026-11-17 22:47 until the next reboot:

```
echo 1 > /sys/module/pm/parameters/dpm_watchdog_enabled
echo 1 > /sys/module/pm/parameters/dpm_watchdog_all_cpu_backtrace
```

A recurrence over 10 s now logs the blocked device and its stack; over 25 s
it panics (record in pstore).

## Second occurrence, with the DPM watchdog armed (dmesg-2.txt:8537-8572)

```
749.313  pm_system_irq_wakeup: 44 triggered edt-ft5406      # double tap wakes s2idle
749.352  PM: suspend exit                                     # screen stays off
749.454  PM: suspend entry (s2idle)
749.682  printk: Suspending console(s)
759.782  edt_ft5x06 1-0038: PM: **** DPM device timeout after 10 seconds; 15 seconds until panic ****
         __synchronize_irq <- disable_irq <- edt_ft5x06_ts_suspend
         <- dpm_run_callback <- device_suspend <- async_suspend
764.391  edt_ft5x06 1-0038: Unable to read gesture: -110
764.391  Pending Wakeup Sources: [timerfd] fp_wakelock -> abort
```

Screen on at 22:52:06.99 (fingerprint) after the abort.

**Confirmed:** the device-suspend phase is blocked in the touch driver's
`disable_irq()`, waiting for the threaded ISR, which is inside the gesture
`regmap_read()` started by the double-tap wake.

**The 15 s is the QUP transfer timeout.** `i2c_3` has no `clock-frequency`,
so i2c-qup uses 100 kHz (`DEFAULT_CLK_FREQ`), and
`xfer_timeout = TOUT_MIN*HZ + MX_DMA_TX_RX_LEN * one_byte_t`
= 2 s + 131072 × 99 µs = 14.98 s (`i2c-qup.c:1923`). Measured: 15.17 s and
15.04 s from the wake IRQ to the -110. The transfer gets no completion at all
(a NACK would fail at once); likely the controller stretching SCL, or QUP not
signalling, right after the wake. Not yet measured which.

The pattern both times: the double tap wakes s2idle, the gesture read hangs
so no `KEY_WAKEUP` is reported, Android re-suspends 100 ms later, and that
suspend then waits out the hung read; power key and fingerprint presses in
that window only take effect when it ends.

## Third occurrence, with I2C/IRQ ftrace (trace-3.txt, dmesg-3.txt:9225-9259)

Trace: i2c events on adapter 1, irq 42 (`i2c_qup`, 78b7000) and 44
(`edt-ft5406`), `suspend_resume`, PM callbacks of 1-0038 / i2c-1 /
78b7000.i2c. Clock = dmesg clock.

```
1013.302521 dpm_resume begin
1013.304674 edt_ft5x06 1-0038 resume (async kworker) -> enable_irq()
1013.304729 irq 44 replayed (ksoftirqd)
1013.304840 irq/44 thread: i2c_write [d3], i2c_read l=1      # gesture read
1013.304857 irq 42 i2c_qup, taken in the irq/44 thread's context, 17 us in
            ... no further i2c_qup interrupt for 15.0 s ...
1013.330724 dpm_resume end
1013.543860 next suspend: edt suspend -> disable_irq() waits
1028.326357 i2c_result ret=-110
```

* The only gesture read in the trace that started inside `dpm_resume` is the
  one that hung. The other gesture reads (after resume) completed.
* First QUP interrupt after the start of a gesture read: 17 us in the
  failing one, 188-353 us in the ten good ones. At 100 kHz two bytes take at
  least ~180 us, so the 17 us interrupt is not transfer progress; it arrives
  while `qup_i2c_xfer_v2()` is still resetting/configuring the core.
  `qup_i2c_interrupt()` with `qup->msg == NULL` writes `QUP_RESET_STATE`
  and returns without completing (`i2c-qup.c`, top of the handler).
* After the -110 the controller keeps raising irq 44 every ~10 ms in gesture
  mode; each 0xD3 read completes and returns 0x00.

Readings (unverified):
1. A stale/spurious QUP interrupt right after system resume is taken during
   transfer setup; the `!qup->msg` path resets the core under the transfer,
   which then never gets another interrupt.
2. The touch controller stretches SCL on the read right after the wake.
   The 17 us interrupt argues for 1: a stretched read would still show the
   normal ~190 us write-phase interrupt first.

QUP system sleep is port code: noirq suspend/resume (`5797186583be`, in
v1.2.7+), not upstream's normal-phase callbacks.

## QUP register state at the timeout (run618-79, RAM boot 23:07)

run618-79 logs QUP state on a transfer timeout. It fired during touch probe:

```
25.064144 i2c_qup 78b7000.i2c: transfer to 0x38 timed out: state 0x1d i2c_status 0x411a700 operational 0x10 error 0x0
25.680339 edt_ft5x06 1-0038: 3 capacitive key(s) configured
```

Decoded with the CAF names (`include/linux/i2c-msm-v2.h` in
kernel_xiaomi_msm8953) and `i2c-qup.c`:

* state 0x1d: RUN, STATE_VALID, I2C_MAST_GEN
* i2c_status: BUS_ACTIVE, BUS_MASTER, I2C_SDA = 1, **I2C_SCL = 0**; none of
  the error bits (mask 0x380003c)
* operational 0x10: QUP_OUT_NOT_EMPTY, the output FIFO still holds tags
* error flags 0

QUP is master with tags queued and SCL low with no bus error: most likely the
touch controller holding SCL (clock stretching). Not proven that QUP's own
state machine is not the one driving it.

The boot-time stall predates this work: touch probe finished 16.2 s after
the adapter registered on v1.2.9 (console-prev.txt: 2.0 -> 18.25 s) and on a
run618-78 boot (6.77 -> 23.12 s), but 0.55 s on another run618-78 boot.

## run618-79 (gesture IRQ released in .complete): first report (trace-4-run618-79.txt)

User report "happened again", 23:11:08. No I2C timeout, no DPM stall.

* 231.695 resume caused by IRQ 43 (edt) **and** IRQ 139 (gf). Gesture read
  now runs inside `dpm_complete` (231.6744), completes in 889 us, value
  0xFE (not double tap, ignored). Fingerprint HAL: FINGER_DOWN, then
  `GF_ERROR_NOT_MATCH` (errno 1006), `onAuthenticated(fid=0)`. Screen stays
  off: the fingerprint did not match.
* 238.348 resume caused by IRQ 43 and IRQ 76 (pwrkey): screen on at
  23:11:16.54. Gesture reads 0xFE (745 us), then 0x24 at 238.519 (482 us)
  once awake.

All three gesture reads after the change ran after `dpm_resume` and
completed in under 1 ms. One sample; not proof the stall is gone.
0xFE is not in the donor FocalTech gesture table; it comes with a touch
that is not a recognised gesture (here, alongside the fingerprint touch).

## run618-79: stall recurs with the IRQ released in .complete (dmesg-5-run618-79.txt:7082-7118)

```
410.963 Resume caused by IRQ 43, edt-ft5406     # double tap, ~23:14:29
411.067 PM: suspend entry (s2idle)               # no wake key reported
421.351 DPM device timeout: __synchronize_irq <- disable_irq <- edt_ft5x06_ts_suspend
425.960 i2c_qup: transfer to 0x38 timed out: state 0x1d i2c_status 0x411a700 operational 0x10 error 0x0
425.960 Unable to read gesture: -110
426.000 Abort: Pending Wakeup Sources: event1 [timerfd] fp_wakelock
```

Wall clock from audit stamps: 426.12 = 23:14:44 (printk time stops in
s2idle; 18 s of sleep between 402.6 and 426.1). logcat is silent
23:14:10.3-23:14:44.4; at 23:14:44.5 fingerprint auth + power key go
through, `Screen on took 7454 ms` (power press queued ~23:14:37).
No ftrace for this one (trace stopped).

Same QUP state as the probe-time hang: SCL low, no error bit. Deferring the
re-enable to `.complete()` did not prevent it; the hang is the first gesture
read after a wake regardless of PM phase. Other wakes this boot (power key,
fingerprint, double tap at 23:13:25-23:14:08) worked, apart from one
fingerprint non-match at 23:11:08.
