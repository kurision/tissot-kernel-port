# Battery, Wi-Fi suspend and platform sleep findings — 2026-11-15

The tested live `magic_pkt` → `any` change prevented a repeated aggregation
teardown/ADDBA wake mechanism without kernel code changes. It does not prove
the entire drain is ROM-side. The [driver review](REPORT-wifi-driver-review-2026-11-15.md)
records missing upstream fixes and other static defects, while platform
sleep remains unresolved.

## Device and artifact identity

- Kernel: `6.18.39-4k-gaf2affcbe144-dirty`, build 69; HEAD `af2affcbe144`.
- Boot ID throughout the comparisons:
  `4e2d5056-ab95-4987-815b-405d9feb63d0`.
- Current local image: `porting/artifacts/snapshot60/boot-run618-59.img`.
  Previously verified SHA-256:
  `0c50da7d1a24b1b6e34f073a9994283372f09275bea342b4f67f5485bec9adaf`.
- Its kernel payload matched `out/Image.gz-dtb`:
  `90419d0b9c6567b066a66fbad19eac974308fcea8c8a73a02e9a37ec803ebca0`.
- Running and local BTF matched, 8,283,323 bytes:
  `8182d478d9d02d674ad763249bbd95048b7b352c225bf115e3b03d3118a4bee7`.
  Header probes used verified structure offsets, not guessed layouts.
- No build, flash or boot cycle was performed during the suspend comparison
  or subsequent driver review.

## Overnight battery evidence

The following is transcribed from the earlier device captures in this
session. The complete original overnight dumpsys export is not preserved in
the current `/tmp/tissot-power-evidence/` directory; do not mistake this
summary for a new overnight measurement.

| Measurement | Captured value |
| --- | --- |
| Unplug | 02:07:56.824, 85%, charge counter 1832 mAh |
| User's remembered starting percentage | 83%; history reaches 83% at 02:24:32.009 |
| Last low reading before reconnect | 56% at 10:12:08.814 |
| USB reconnect | 10:12:51.486, 56%, charge counter 1409 mAh |
| Unplugged duration | About 8 h 4 min 55 s |
| Percentage loss from recorded unplug | 29 points, about 3.59 points/hour |
| Charge-counter difference | 423 mAh, about 52.3 mA averaged over the interval |
| Batterystats discharge estimate | 422 mAh; 402 mAh while screen off |
| Time awake on battery | 18 min 7.969 s, about 3.7% |
| Screen-off awake time | 13 min 39.683 s |
| Screen-on time | 4 min 28.286 s |
| Deep Doze time | 7 h 52 min 19 s, about 97.4% |
| Wi-Fi RX IRQ attribution | IRQ 127, 1324 wakes, 8 min 2.088 s attributed awake |
| RTC attribution | IRQ 22, 162 wakes, 3 min 31.567 s attributed awake |

The gauge delta is not an independent power measurement or a battery-capacity
test. Doze/software suspend and low CPU awake time do not prove deep SoC
collapse. Wi-Fi “kernel active” accounting is not CPU awake time. The ROM's
CPU power profile has zero-current entries for several high frequencies, so
its per-app CPU energy ranking cannot reliably identify the culprit here.

## Suspend tracing: the driver receives the callback

The first isolated trace recorded 11 Wi-Fi suspend callbacks and 11 firmware
host-suspend sends, all returning zero. It captured 11 machine-suspend spans
totalling about 548.22 seconds, with a longest span about 295.22 seconds.
PSCI events requested core `0x40000003` and cluster `0x41000053` states;
they did not show a system-level state. A requested PSCI state is not proof
that the hardware accepted or achieved it.

A first Ethernet-header capture contained no suspend cycles and was excluded
from wake-cause conclusions. The valid retry recorded seven successful
suspend callbacks; a later raw 802.11 trace identified Action/Block Ack
Request sequences after four Wi-Fi wakes. The focused comparison below then
decoded ADDBA requests instead of inferring their category from frame length.

`wcn36xx_smd_wlan_host_suspend_ind()` returns the RPMSG transport result;
zero is not a firmware acknowledgment that receive filtering was applied.
The RX IRQ remains wake-enabled intentionally while normal IRQ handling is
disabled for suspend. Those two IRQ states are independent.

## Focused MAGIC versus ANY comparison

The ROM's vendor config, overlay and active data config all select
`wowlan_triggers=magic_pkt`. The temporary helper first read the live trigger
as `magic_pkt`, then set/read back `any` through nl80211. It did not edit
those configuration files.

| Observation | MAGIC baseline | Temporary ANY |
| --- | --- | --- |
| Captured Wi-Fi suspend calls | 6 | 8 |
| `wowlan.any` at suspend | 0 throughout | 1 throughout |
| Aggregation teardown calls | 6 | 0 |
| Repeated TID 5 ADDBA wake → create → next-suspend delete | Twice captured | Not captured |
| Other ADDBA handling | Additional request after reconnect | One TID 4 request while already awake after delta-SOC wake |
| Unplugged screen-off window | 11:35:50.126–11:38:09.432 | 11:45:41.876–11:49:06.451 |
| Wi-Fi wakes in that unplugged window | One unicast-data wake, two ADDBA wakes | One unicast-data wake |
| Trace/probe losses | None | None |

The windows are short and not equal; background traffic differs. These counts
are not a measured percentage reduction in wake rate or battery use. ANY
preserved sessions across the captured suspend transitions. It did not stop
all Wi-Fi wakeups or establish an overnight battery fix.

### Preserved key trace rows

The filenames and line numbers refer to the original complete captures.
The reduced rows below preserve timing and event fields without payloads or
full addresses.

```text
aggregation-magic.txt
391  36861.230852 agg_teardown reason=1
398  36861.242753 wifi_suspend wow_any=0
470  36908.727443 wifi_rx_80211 length=33 frame_control=0xd0 receiver_octet=2
471  36908.727513 agg_addba_request
472  36908.727527 agg_action action=0 tid=5 timeout=0
475  36908.728898 agg_action_ret ret=0
494  36909.032343 agg_teardown reason=1
495  36909.032355 agg_action action=1 tid=5 timeout=0
497  36909.042273 wifi_suspend wow_any=0
563  36929.408065 agg_addba_request
564  36929.408075 agg_action action=0 tid=5 timeout=0
567  36929.409353 agg_action_ret ret=0
586  36929.682206 agg_teardown reason=1
587  36929.682217 agg_action action=1 tid=5 timeout=0
589  36929.692386 wifi_suspend wow_any=0

aggregation-any.txt
420  37452.976044 wifi_suspend wow_any=1
456  37517.427664 wifi_suspend wow_any=1
504  37568.381504 agg_addba_request
505  37568.381522 agg_action action=0 tid=4 timeout=0
506  37568.383032 agg_action_ret ret=0
563  37569.121500 wifi_suspend wow_any=1
608  37579.047408 wifi_suspend wow_any=1
785  37603.916732 wifi_suspend wow_any=1
829  37657.471913 wifi_suspend wow_any=1
1012 37668.901208 wifi_suspend wow_any=1
1048 37718.434237 wifi_suspend wow_any=1
probe profile: agg_teardown hits=0, missed=0
```

`action=0` is RX aggregation start, `action=1` is RX stop, and `reason=1`
is `AGG_STOP_LOCAL_REQUEST` in this tree. Battery history identifies the
two baseline ADDBA resumes as `127 wcn36xx_rx` at 11:36:38.178 and
11:36:58.852. The ANY unicast wake is at 11:47:47.960; a second history
entry at 11:47:48.203 belongs to the same traced machine-suspend cycle.
Some ANY capture events occurred after electrical USB reconnection and are
excluded from the unplugged wake comparison.

Full local captures:
[MAGIC aggregation trace](/tmp/tissot-power-evidence/aggregation-magic.txt),
[ANY aggregation trace](/tmp/tissot-power-evidence/aggregation-any.txt),
[MAGIC wake history](/tmp/tissot-power-evidence/aggregation-magic-wakes.txt),
[ANY wake history](/tmp/tissot-power-evidence/aggregation-any-wakes.txt),
[earlier comparison summary](/tmp/tissot-power-evidence/report.txt).

## Hardware sleep remains a separate investigation

Repeated readings before and after valid suspend tests showed:

- APSS shutdown count, XO shutdown count and associated timestamps/durations
  remained zero; active-cores mask remained `0x1`.
- `qcom_stats/vlow` and `vmin` counts/durations remained zero.
- Other RPM master counters, including PRONTO, MPSS and LPASS, advanced in
  the earlier captures. APSS XO statistics are per-master, not automatically
  a SoC-wide oscillator measurement.
- The running kernel exposes only `[s2idle]` in `mem_sleep`.
- `out/.config:7536` has `CONFIG_QCOM_MPM` unset. The board DTS models core
  and cluster PSCI domains, without a system-level idle domain/MPM setup.
- The donor `msm8953-pm.dtsi:46–76` describes system power collapse and
  `qcom,notify-rpm`. Its path coordinates RPM/MPM before that state.

This is evidence of a platform integration gap worth investigating, not a
verified single cause or a prediction of achievable battery savings. Cluster
usage and rejection counters are both nonzero; requesting a cluster state
does not establish system collapse. A correct solution needs validated wake
IRQ routing, RPM notification, system-domain state and timer behavior.
Enabling `CONFIG_QCOM_MPM` alone is not a complete fix.

References: [upstream MPM driver](https://raw.githubusercontent.com/torvalds/linux/master/drivers/irqchip/irq-qcom-mpm.c),
[system suspend flow](https://docs.kernel.org/admin-guide/pm/suspend-flows.html),
[IRQ wake semantics](https://docs.kernel.org/core-api/genericirq.html#c.irq_set_irq_wake).

## Related observations from this session

- Geekbench: ROM kernel 209 single / 1097 multi; earlier custom-kernel result
  209 / 1036 was on the previous ROM build. The multi score differs by about
  5.9%, but the comparison does not isolate kernel performance. Custom maximum
  CPU frequency was 2.784 GHz versus the ROM kernel's 2.016 GHz; no matched
  frequency/thermal/performance test was performed.
- Thermal sensors: after the successful custom-image retry, the user saw
  GPU, SoC and battery entries in DevCheck. Nineteen thermal zones exposed
  readable temperatures, including CPU TSENS zones. DevCheck's CPU dashboard
  label was not confirmed; readable sysfs data and app labeling are distinct.
- The earlier failed temporary boot did not produce a proven reset cause.
  Its logdump matched stale prior evidence. A retry after the user-requested
  logdump clear booted successfully. Do not attribute that reset to Wi-Fi,
  thermal sensors or the static driver issues without new evidence.

## Current state and next work

The live trigger was restored to `magic_pkt` and read back. All fourteen
temporary probes, `instances/tissot-power`, and the phone helper were removed.
Existing `wifi` and `drm` trace instances were preserved. No permanent ANY
setting, ROM file edit or kernel fix is active from this investigation.

The two Markdown reports were explicitly approved for this checkout as an
exception to the normal external-notes rule. They are uncommitted. Kernel
source remains unchanged by this review.

Next work is to approve the desired persistent WoWLAN policy, perform a
longer unplugged/overnight comparison, address the review's narrow driver
fixes, and investigate RPM/MPM/system collapse independently. Kernel source
edits need their own approval, and no kernel build is authorized by these
reports. Crash/race/error-path consequences and overnight savings remain
unverified.
