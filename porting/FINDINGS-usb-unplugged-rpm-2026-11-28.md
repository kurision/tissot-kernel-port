# USB while unplugged: full re-init every s2idle, glue clocks never gated (2026-11-28)

Continues the Codex session of 2026-11-28 ("Trace overnight drain and USB
fix", ~/.codex/sessions/2026/11/28/rollout-2026-11-28T09-19-56-*.jsonl),
which ran out of usage before saving anything.

Kernel on phone: 6.18.64-4k-g5b0542811d5b (same boot, up ~20 h).
Capture: phone /data/local/tmp/usbtrace-19700111-073632/ (recorder disabled by
Codex; boot hook moved to /data/adb/usbtrace.sh.disabled). Local copy pulled to
the session scratchpad (not durable).

## Evidence (verified from the capture)

- 3443 suspend entries, 2964 reached freeze. 2840 of those ended by a wake IRQ:
  wcn36xx_rx 2528, pm8xxx_rtc_alarm 286, delta-soc 22.
- Every one of those resumes re-inits the dwc3 core and QUSB2 PHY:
  2906 dwc3_set_prtcap, 3186 bb_clk1 / gcc_qusb_ref_clk enable+disable pairs.
- `failed to enable ep0out`: 13, all on a resume (dpm_resume), each one a
  `Set Endpoint Configuration` [401] on ep0out -> `Timed Out` ~3-4 ms after
  `Start New Configuration` succeeded (trace.txt:23177 first). GUSB2PHYCFG =
  0x2400 (SUSPHY clear).
- `QUSB2PHY pll lock failed`: 280 (status 0x00 x154, 0x10 x125, 0x19 x1), all
  recovered on the msm8953 retry (4ebc399a50ce). **0 of 13** EP0 timeouts
  share a cycle with a PLL miss -> independent failures.
- Timing ref-clk-enable -> CSftRst -> SNC does not separate good (2893) from bad
  (13) resumes.
- With 5b0542811d5b, a failed `__dwc3_gadget_start()` leaves RUN_STOP clear, the
  next suspend's soft disconnect returns 0, `dwc3_core_exit()` runs and the
  following resume re-inits cleanly. So the wedge self-heals; the EP0 error is
  still dropped by `dwc3_resume_common()` (`dwc3_gadget_resume()` return ignored).
- **Zero** clk events for any `gcc_usb30_*` clock in the whole overnight trace;
  `gcc_usb30_master_clk` enable_count 1 @ 133.33 MHz live.
  `dwc3_qcom_suspend()` returns early ("core active; keeping glue clocks on")
  whenever the core is not runtime-suspended, so glue clocks and the USB
  interconnect vote (`dwc3_qcom_interconnect_disable()` is on the same path)
  stay on through every s2idle.
- 7000000.usb power/control = on, runtime_status active. dwc3 core probe calls
  `pm_runtime_forbid()` (since 802ca85067e1, 2012); c29d73e6aacf already notes
  "nothing on this port does that [write auto] yet".
- 79000.phy runtime_usage 2908 and climbing: devlink
  `platform:79000.phy--platform:7000000.usb` has runtime_pm=1;
  `dwc3_pm_resume()` -> `pm_runtime_set_active()` -> `__pm_runtime_set_status()`
  -> `rpm_get_suppliers()` takes a supplier ref every resume; documented in
  runtime.c to be dropped on the consumer's next runtime suspend, which never
  happens. Symptom of the same forbid, not a separate leak.

## Earlier related evidence (commit c29d73e6aacf message)

With power/control=auto and no cable, the core runtime-suspended and stayed
suspended through ~48 system suspends (direct_complete), and the RPM sleep set
was seen holding 240 MB/s USB-DDR votes when the glue did not gate. APSS XO
shutdown 0 then too (before c29d73e6aacf fixed the status test).

## Conclusion (unverified on device)

The port never lets the dwc3 core runtime-suspend, so with no cable:
1. every s2idle wake does a full core + PHY + BB_CLK1 re-init, exposing the
   ~9.5 % PLL-miss and ~0.45 % EP0-DEPCFG-timeout rates;
2. glue clocks and the USB interconnect vote are never released -> a plausible
   XO-shutdown blocker (APSS XO count 0 overnight).

## Proposed next test (no kernel build)

    echo auto > /sys/devices/platform/soc@0/70f8800.usb/7000000.usb/power/control

then unplug overnight with the recorder off, and check: APSS XO shutdown count,
gcc_usb30_master_clk enable_count, 79000.phy runtime_usage, absence of
PLL/EP0 messages, and that ADB enumerates on replug (VBUS resume path from
a7a0ec763d6f; f377c17660fc notes the host-resume-while-suspended limitation).

If it holds, kernel option: `pm_runtime_allow()` on the core from the legacy
glue after the core probes (cf. the 2023 Linaro dwc3-qcom series that dropped
the glue's forbid), and propagate the `dwc3_gadget_resume()` error.

## Separate lead

wcn36xx_rx ended 2528 of 2964 sleeps overnight: WLAN RX wakeups dominate the
wake count; see FINDINGS-wifi-power-2026-11-15.md.
