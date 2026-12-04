# Wi-Fi driver port review — 2026-11-15

The suspend callback is working, and changing the live WoWLAN trigger to
`any` prevented the observed aggregation teardown/ADDBA wake loop. This does
not establish that the driver is free of defects: the review found missing
upstream fixes and additional error/lifetime problems in the current code.
None of those static findings is a reproduced cause of the overnight drain.

## Scope and evidence

- Tree: `6.18-lts`, HEAD `af2affcbe144`, running kernel
  `6.18.39-4k-gaf2affcbe144-dirty`, build 69.
- Device boot ID: `4e2d5056-ab95-4987-815b-405d9feb63d0`.
- Driver: upstream `wcn36xx` plus Android compatibility, WCN3680 PMF,
  TX-completion, PNO and suspend-filter adaptations. This is not a wholesale
  forward-port of the donor prima driver.
- Reviewed power transitions, aggregation, RX DMA ownership/teardown,
  firmware-response validation, the local IPv6 NS changes and relevant
  Android compatibility glue. This is a focused review, not a complete
  security or networking audit.
- Four pre-existing modified files (`main.c`, `smd.c`, `hal.h`, `wcn36xx.h`)
  were read and left unchanged. The running image includes the NS changes;
  its BTF layout was previously matched to `out/vmlinux`.
- The linked [consolidated findings](FINDINGS-wifi-power-2026-11-15.md)
  preserve the key runtime evidence. Full header-only captures remain in
  `/tmp/tissot-power-evidence/`; that directory is temporary.

“Source-confirmed” below means the problematic code/API sequence is present.
It does not mean its failure was triggered on the phone. Priority describes
follow-up order, not an estimated battery contribution or exploitability.

## Runtime finding: ROM/driver WoWLAN integration mismatch

The ROM selects `wowlan_triggers=magic_pkt` in:

- `/vendor/etc/wifi/wpa_supplicant.conf:12`
- `/vendor/etc/wifi/wpa_supplicant_overlay.conf:4`
- `/data/vendor/wifi/wpa/wpa_supplicant.conf:12`

[mac80211 suspend](../net/mac80211/pm.c):41 deliberately tears down BA
sessions unless `wowlan->any` is set. The baseline trace recorded six
teardowns, and twice recorded an ADDBA wake, successful RX-session creation
for TID 5, then session deletion at the next suspend. The ANY comparison
recorded eight suspend calls with `wow_any=1` and zero teardowns. It did not
repeat that ADDBA wake/teardown loop. One ordinary unicast wake remained in
the unplugged ANY interval.

This is a tested configuration remedy for that mechanism, not proof that
all Wi-Fi wakes or battery drain are fixed. The unplugged windows differed
in length and background activity; no percentage improvement is inferred.

History matters here. Upstream commit `1e2e8ee95734` introduced the current
WoWLAN flags and explicitly described its “magic” behavior as simple IPv4
or IPv6 unicast wake. Our driver inherits that behavior. Therefore the
absence of a separate `ENTER_WOWL_REQ` implementation is not sufficient to
call this a newly introduced porting defect. Upstream commit
`27392719541c` explains why `any` retains aggregation.

Sources: [WoWLAN flag patch](https://lore.kernel.org/linux-wireless/20210605011140.2004643-13-bryan.odonoghue@linaro.org/),
[current mac80211 suspend code](https://raw.githubusercontent.com/torvalds/linux/master/net/mac80211/pm.c).

## Source findings

### R1 — Prioritize the existing upstream TX-ack timer teardown fix

Location: [dxe.c](../drivers/net/wireless/ath/wcn36xx/dxe.c):1058.

`wcn36xx_dxe_deinit()` uses `timer_delete()`, then tears down state that a
running `wcn36xx_dxe_tx_timer()` can still use. `free_irq()`
synchronizes IRQ handlers, not that timer callback. The teardown sequence
therefore has the use-after-free risk fixed upstream by
`d9be5e755307` using `timer_shutdown_sync()`. The timer is initialized again
on the next driver start. Inspection of `out/vmlinux` also showed the
deinit function calling `timer_delete`, so this is not merely a stale
source-only observation.

Status: source/binary-confirmed missing fix; teardown race not reproduced.
Inherited upstream code, not established as a new local regression.
Do not replace the separate `timer_delete()` in the normal TX-completion
path indiscriminately; that path runs under a spinlock and has a different
purpose.

Next check: backport the narrow upstream teardown fix after approval;
verify start/stop and outstanding-TX teardown under suitable race checking.
[Upstream fix and rationale](https://kernel.googlesource.com/pub/scm/linux/kernel/git/wireless/wireless/+/d9be5e75530772fc31637070d51e5717d6aeaa2a).

### R2 — Restore the missing TRIGGER_BA candidate-length validation

Location: [smd.c](../drivers/net/wireless/ath/wcn36xx/smd.c):2797–2816.

The parser checks the fixed response size and `candidate_cnt`, then reads
the first candidate without checking that its bytes were received. A short
response claiming one candidate can feed stale/out-of-message data into BA
state. Upstream fix `b5e6f21923ca` adds the missing candidate-size check;
the corresponding stable commit exists locally as `d0b57bcd0dac` on another
history line, but is not an ancestor of this HEAD.

Status: source-confirmed missing validation; malformed firmware response
not injected. No link to the observed ADDBA loop is established.
Next check: restore the guard and exercise short/fixed-only/full response
boundaries in a focused host parser test before device testing.
[Current upstream parser](https://raw.githubusercontent.com/torvalds/linux/master/drivers/net/wireless/ath/wcn36xx/smd.c).

### R3 — Restore the missing PRINT_REG_INFO count bound

Location: [smd.c](../drivers/net/wireless/ath/wcn36xx/smd.c):3086–3104.

The indication verifies only its fixed header, then uses firmware's
`rsp->count` to iterate over the variable register array. The count is not
bounded by the received length. Upstream `df2187acfca6` fixes this; its local
stable counterpart is `23d210877968`, also not an ancestor of this HEAD.
Register reads are in debug logging, so the read hazard depends on that
logging being evaluated; the unchecked iteration itself also needs a bound.

Status: source-confirmed missing validation; malformed indication not
injected. The oversized synchronous-response check at `smd.c:3658` **is**
present. Do not claim that all three related firmware hardening fixes were
lost, or that a specific merge reverted them: ancestry does not prove that.
Next check: restore the existing upstream count-vs-length guard and test
empty, truncated and exact-length register lists.

### R4 — Repair RX allocation failure and DMA cleanup paths

Locations: [dxe.c](../drivers/net/wireless/ath/wcn36xx/dxe.c):316, 332,
968, 999, 1034 and 1069.

`wcn36xx_dxe_ch_alloc_skb()` ignores failures from `wcn36xx_dxe_fill_skb()`
and always reports success. Initialization then enables RX with a potentially
unfilled descriptor. Normal RX completion does unmap the old buffer, but
the buffers still owned by the rings at deinit are freed by
`wcn36xx_dxe_ch_free_skbs()` without matching `dma_unmap_single()` calls.
Initialization error labels also release descriptor allocations without
releasing already-populated RX buffers/mappings.

Status: source-confirmed ownership/error-path defects, also present in the
current upstream source inspected. Allocation failure and mapping leakage
were not reproduced on this phone; their platform-specific consequences
are unverified. These findings do not explain connected, steady-state
overnight wakes by themselves.

Next check: treat RX allocation, partial unwind and normal deinit as one
ownership change; propagate errors and unmap/free each acquired buffer
exactly once. Use allocation failure injection, DMA API checking and
repeated start/stop when a diagnostic build is authorized.
[Upstream DXE code](https://raw.githubusercontent.com/torvalds/linux/master/drivers/net/wireless/ath/wcn36xx/dxe.c),
[DMA API contract](https://docs.kernel.org/core-api/dma-api-howto.html).

### R5 — Balance RX IRQ wake enable across driver lifetime

Locations: [dxe.c](../drivers/net/wireless/ath/wcn36xx/dxe.c):569 and 1056–1058.

The driver calls `enable_irq_wake(rx_irq)` at IRQ setup, ignores its result,
and has no matching `disable_irq_wake()` at deinit. The IRQ core maintains
a separate `wake_depth`; freeing an IRQ action is not a matching wake
disable. Repeated starts/stops can leave unbalanced wake bookkeeping.

Status: source-confirmed imbalance, inherited in the upstream code inspected.
Actual wake-depth accumulation and power impact were not measured. Leaving
RX wake enabled **during an active Wi-Fi suspend** is intentional and must
not be removed as a blanket battery workaround.

Next check: track successful wake enable, unwind/disable it at the matching
lifetime boundary, and verify repeated Wi-Fi start/stop plus wake routing.
[IRQ API contract](https://docs.kernel.org/core-api/genericirq.html#c.irq_set_irq_wake).

### R6 — Power-save, aggregation and resume failures are hidden from callers

Locations: [main.c](../drivers/net/wireless/ath/wcn36xx/main.c):307–319,
414, 1269–1274, 1332 and 1344;
[smd.c](../drivers/net/wireless/ath/wcn36xx/smd.c):2820–2856.

- `wcn36xx_change_ps()` discards BMPS results and `.config` returns zero.
  Firmware can remain out of BMPS while mac80211 believes configuration
  succeeded. The existing repeated-failure disconnect mechanism is not
  immediate error propagation.
- RX aggregation ignores `wcn36xx_smd_add_ba()` failure after session
  allocation. TX aggregation ignores `wcn36xx_smd_trigger_ba()` failure.
  The latter helper also writes `ba_info[tid]` to `*ssn` on failure paths
  where that stack array was not populated. This needs both output-on-success
  handling and caller/error-unwind review; merely adding R2's length guard
  does not resolve these separate error paths.
- Resume discards host-resume/offload-cleanup failures and returns success.
  The NS slot bitmap preserves failed slot clears for retry, which helps,
  but does not make every firmware restore operation succeed.

Status: source-confirmed error-handling weaknesses, substantially inherited
from upstream. The recent traced BMPS, aggregation and resume calls returned
zero, so these failure paths are **not demonstrated drain causes**.
Next check: focused firmware-error/timeout tests, with correct cleanup of
partially created BA sessions, then a small patch for each coherent path.

## Port adaptations checked without finding a new defect in this pass

- **NS wire ABI:** for firmware 1.5.1.2, the local packed `pronto` tail has
  BSS at offset 72 and slot at 73 within the 77-byte NS block. This matches
  donor `riva/inc/wlan_hal_msg.h:4589–4590`. Compiled BTF confirms the
  layout. The four cached addresses become separate slot requests; the
  two target fields in each request have not been enlarged on the wire.
- **NS addressing/lifetime:** the solicited-node multicast address and
  per-slot target/MAC construction follow donor `wlan_hdd_early_suspend.c`.
  Tentative/DAD-failed addresses are excluded. The notifier's address
  snapshot lock is released before sleeping firmware operations. Partial
  slot installation is recorded before send and failed clears remain tracked.
  These observations do not prove that firmware answers every ARP/NS query
  correctly while the host sleeps; packet-level offload verification remains.
- **TX completion:** local commit `356963884072` deliberately accepts the
  documented 12- and observed 16-byte layouts while rejecting other lengths.
  Its commit body records the earlier 214/214 16-byte samples. Keeping only
  the upstream 12-byte parser would discard that established compatibility.
- **PNO:** local commit `3a98a6ed2da9` documents the base HAL layout and the
  donor's timeout/stop semantics. The deliberate timeout handling is not
  automatically a bug. Screen-off reconnect/roam and concurrent scan/stop
  are still not verified by these associated-suspend tests.
- **PMF:** skipping firmware GTK rekey offload on MFP networks is intentional:
  the legacy response cannot supply replacement IGTK material to the host.
  WPA3/PMF long-sleep rekey remains a separate test gap.

## Checks and limits

- Ran bundled kernel change triage and API-pattern scan on the four existing
  modified Wi-Fi files; read driver, review and forward-porting guidance.
- `git diff --check`: passed. Strict checkpatch on the existing four-file
  diff: 0 errors, 0 warnings, 0 checks, 307 lines checked. This reports the
  existing patch's style, not proof of correct device behavior.
- API scan advisories include existing pointer logging/workqueue usage;
  suggestions specific to v7.0+ allocation helpers do not apply to 6.18.
- Read local commit bodies and checked ancestry before classifying missing
  fixes. Cross-checked current upstream sources and the donor implementation.
- Inspected compiled BTF and TX-ack teardown disassembly without rebuilding.
- Validated both reports' local links and all 26 embedded trace rows against
  the original captures. Document checkpatch excludes only the generic
  `FILE_PATH_CHANGES` advisory for these new, uncommitted report files.
- No new phone tracing, Wi-Fi restart, kernel edit, build, Sparse run,
  fault injection, KASAN, lockdep or DMA API test was performed for this review.
  Those diagnostic options are disabled in the current build.
- The temporary ANY comparison was restored to `magic_pkt`; all diagnostic
  probes and the phone helper were removed. No persistent remedy is installed.

## Follow-up order

1. Preserve the WoWLAN configuration finding and separately approve a
   persistent, kernel-appropriate ANY configuration plus overnight testing.
2. Backport R1–R3 as focused changes with boundary/race checks, preserving the
   existing local firmware compatibility work. Source edits need approval;
   kernel builds require a separate user request.
3. Address RX ownership/wake balance and error propagation in separate,
   reviewable changes with their own failure-path validation.
4. Continue the independent RPM/MPM/system-sleep investigation described in
   the findings file. No driver cleanup here proves deep SoC sleep or its
   battery effect.
