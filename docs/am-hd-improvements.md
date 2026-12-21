# AM HD improvements in our nrsc5 fork

HiDef Radio decodes HD Radio with a fork of [nrsc5](https://github.com/theori-io/nrsc5) (v3.2.0 base) and a patched faad2 (2.11.2). This page describes the AM HD improvements we built and tested, in that fork and in the app:

1. **Soft-decision AM demodulation**, with per-carrier channel-state information (CSI) and impulse weighting.
2. **End-to-end AM MA1 P3 enhanced audio (stream 1) decoding.** This builds on nrsc5 [PR #245](https://github.com/theori-io/nrsc5/pull/245), [PR #475](https://github.com/theori-io/nrsc5/pull/475) and [Issue #487](https://github.com/theori-io/nrsc5/issues/487).
3. **AM re-lock after a lost sync:** a one-line fix for a stock nrsc5 bug.
4. **Holding on to AM HD through a short gap:** part of the app's blend.

All four ship in HiDef Radio 1.5.1. If any of this is useful upstream, we're happy to share diffs and unit tests, or to break pieces out into PRs.

---

## 1. AM HD soft decisions, per-carrier CSI and impulse weighting

Files: `sync.h`, `sync.c`, `decode.h`, `decode.c`.

Stock nrsc5 slices AM HD symbols (MA1 and MA3) to unweighted hard bits (±1) before the K=9 Viterbi decoder. That throws away several dB on AM. There, IF/antenna tilt, adjacent-channel splatter, analog audio leaking into the tertiary carriers and impulse noise all vary sharply by bin and by symbol.

### Max-log LLR quantization (`sync.c`)

- **The formulas.** Hard slicing is replaced with exact piecewise-linear max-log LLR formulas per axis (QPSK, 16-QAM and 64-QAM), in nrsc5's native bit order (`qpsk` / `gray4` / `gray8`):

  ```
  QPSK:   d  = 2y
  16-QAM: d0 = (y < -1) ? 4y + 2 : (y > 1) ? 4y - 2 : 2y
          d1 = 2(1 - |y|)
  64-QAM (a = |y|, s = sign(y)):
          d0 = s * (a<=1 ? 2a : a<=2 ? 4a-2 : a<=3 ? 6a-6 : 8a-12)
          d1 = (a<=1 ? 6-4a : a<=3 ? 4-2a : 10-4a)
          d2 = 2(1 - |a-2|)
  ```

- **Clamping.** `y` is clamped at the outer constellation level + 1 (4.5 / 2.5 / 1.5), using if/else so that NaN is preserved.
- **Quantization to `int8_t`:** `q = clamp(lroundf(K * d / var), -64, +64)`, where `+` means bit 1. `K = 3` for P3 (MA1 S and T) and PIDS; `K = 2` for P1 and MA3 S/T.
- **Never zero, NaN-safe.** A data bit that rounds to 0 takes the hard slicer's sign (±1), so `bit_errors` and the reported AM BER keep their exact meaning. NaN falls back to the hard bit, and non-finite variances are never stored.
- **Viterbi metric headroom.** `conv_dec.c` and the SIMD headers are untouched. With ±64 inputs, the `int16_t` K=9 path metrics keep about 2× headroom even under saturation. Ideal 30 dB MER symbols peaked at 11,616 on E1, 8,192 on E2 and 14,912 on unpunctured PIDS, with 0 `int16` wraps.

### Per-carrier, per-block CSI (`var`)

- **The estimate.** A decision-directed MSE (`var`) is estimated per carrier, per 32-symbol block, over the 30 data symbols. It skips the 2 training symbols per carrier; PIDS skips n = 8 and 24.
- **Smoothing.** EMA (0.5 weight on the old value) for PL, PU, S, PIDS and MA3 T. No EMA for MA1 T, where the analog program's loudness swings the tertiary noise quickly.
- **Variance floors:** 0.005 (T), 0.025 (S/PIDS), 0.042 (64-QAM). There is no upper cap.
- **Resets.** The state resets:
  - on `sync_reset()`, which also clears `samperr` and `angle` so no stale state survives a retune;
  - on every COARSE → FINE transition;
  - on MA1 ↔ MA3 service-mode changes.

### Per-symbol impulse suppression

- **Detection.** For each symbol n, compute `e[n]`, the median decision-directed error across the 50 primary carriers (excluding each carrier's 2 training symbols). Then compute `r[n] = e[n] / max(median(e), 0.021)`.
- **On an impulse hit** (`r[n] > 3`):
  - every carrier's variance (PL, PU, S, T, PIDS) is scaled by `r[n]` for that symbol;
  - hit symbols are left out of the variance update. If fewer than 16 unhit symbols remain in a block, the stored variance is kept.
- **PIDS.** PIDS soft bits are generated after primary equalization (and still decoded before P1), so PIDS gets the same impulse weighting.

### Buffers and interleavers (`decode.h`, `decode.c`, `sync.h`)

- **Wider symbol buffers.** The AM symbol buffers (`buffer_pl/pu/s/t`) become `int8_t` with 6 soft bits per symbol. This is MA3-safe: the `memcpy` offsets and lengths are ×6, and the soft arrays moved into `sync_t`, off the stack.
- **LLRs passed directly.** The deinterleaver arrays (`bl`..`emu`, `p1_am`, `p3_am`), `bit_map`, `interleaver_ma1` and `decode_process_pids_am` take `int8_t` LLRs directly. Punctured slots and the disabled PIDS-1 stay 0.
- **FM unchanged.** The FM code paths are untouched, and output is bit-identical across our FM regression suite.

### Measured results

From 161 real recordings of 3 AM HD stations, plus lab tests:

- **AWGN** (1 dB steps, 3 stations): soft ≥ hard at every step. P1 gained **+4.9 to +5.6 dB at the 95 % CRC point** and +3.7 to +4.4 dB at the 50 % point.
- **P3 header decode, hard → soft,** at 3 field sites:

  | Site | Hard | Soft |
  |---|---|---|
  | A | 40.4 % | 94.0 % |
  | B | 72.0 % | 92.8 % |
  | C | 13.3 % | 70.2 % |

- **Real-world P1 (161 takes):** never fewer headers than hard slicing; 0 sign mismatches; 0 NaNs.
- **Impulses and a CW jammer:**
  - Under synthetic 1–3 symbol impulses (−10 to +20 dB), soft ≥ hard on every take. For example, at +20 dB with noise, P1 headers went 74 → 142.
  - On real recordings, the impulse rule triggers on only 0.011 % of symbols (134 of 1,269,376).
  - Under a 3-bin CW jammer on primary bins, P1 stayed ≥ 99.5 %.
- **Verification.** A standalone unit test (`softllrtest.c`) ran 10,246,829 checks with 0 failures. It covers brute-force max-log equivalence, exact boundary signs, NaN/Inf, the impulse weights and the resets. It is clean under ASan/UBSan (including forced MA3) on arm64 and x86_64.

### Side finding: the −0.06 rad carrier offset in `acquire.c`

`acquire.c` carries a `TODO: Investigate why 0.06 is needed`, so we tried 0.00 rad across 64 takes.

- **What 0.00 rad fixes.** It removes the AM FFT window's carrier leak into the even low-k tertiary bins, lifting k = 2..8 by +6 to +12 dB.
- **What it costs.** Overall P3 decode gets worse: site A 94.0 → 79.0 %, B 92.8 → 85.3 %, C 69.5 → 64.3 %.
- **Why.** −0.06 rad sits near the phase where the analog AM audio cancels in the `Y(+k) − conj(Y(−k))` fold on the secondary and upper tertiary carriers.

We left −0.06 rad as it is.

---

## 2. AM MA1 P3 enhanced audio (stream 1) decoding

Files: faad2 2.11.2 HDC patch, and nrsc5's `output.c`.

Working from real captures of XEKAM 950 (MA1, full bandwidth), one of only two AM HD stations in Mexico, with over 93 % P3 CRC, we audited PR #245 at the bit level. We found why it failed about 8 % of frames and over-read SBR, then ported a clean implementation onto faad2 2.11.2 and nrsc5 v3.2.0.

### Root causes found in PR #245

- **CRC-skip `seq` drift.** PR #245's `frame.c` skipped `seq = (seq + 1) & 0x3f` on CRC-failed slots. That shifted the rest of the PDU and caused ONLY_LONG vs. EIGHT_SHORT (`0x5c`) mismatches: about 8 % `readics failed`. Stock v3.2.0 already increments `seq` per slot and uses `PACKET_FLAG_CRC_ERROR`, so porting onto v3.2.0 removed this at once.
- **The MDCT syntax is bit-exact.** Direct hex inspection of aligned stream 1 packets confirmed PR #245's enhanced element layout:
  - `ics_reserved_bit`;
  - `max_sfb` 38 long / 11 short, without repeating `scale_factor_grouping`;
  - `ms_mask_present = 2`;
  - `tns1` / `tns2`;
  - the `ics1` residual refinement and the `ics2` side channel;
  - followed immediately by the `0xD` enhanced SBR marker.

### faad2 2.11.2 HDC patch (`NeAACDecDecodeHDC(core, enh)`)

- **Core TNS before refinement.** PR #245 parsed the core `ics->tns` but never applied `tns_decode_frame()` to the core `spec_coef` before `spec_coef1 += spec_coef`. The encoder forms `ics1` as a residual against the TNS-filtered core spectrum, so skipping core TNS caused clicks on speech plosives. Applying core TNS first removed them.
- **Enhanced SBR (`hdc_sbr_enhanced_sce`).** The fix makes enhanced SBR parsing after `0xD` use the 1-bit core SBR coupling flag:
  - `bs_coupling = 1` on ch 1, while ch 0 stays uncoupled;
  - `amp_res[1] = amp_res[0]`, and the grid/invf are copied from ch 0;
  - `unmap_envelope_noise()` is gated.

  Results:
  - all −10 to −26 bit SBR over-reads are gone: 0 negative over-reads across 2,282 frames;
  - 96.9 % of frames now end within 0–7 padding bits of the end;
  - false `add_harmonic` triggers dropped from 725 to 9.

  The fallback for an `enh` without `0xD` is also fixed, so core SBR is never skipped.
- **One CPE pipeline, with a neutral fallback.** Toggling between `ID_SCE` (P3 missing) and `ID_CPE` (P3 present) left ch 1's MDCT overlap-add buffers (`fb_intermed[1]`, `window_shape_prev[1]`) and the CPE SBR state stale. About 70 % of frames after a gap glitched. AM block types 5/6 now stay in one CPE pipeline, even when `enh == NULL` or a frame fails to parse. In that case it:
  - copies the core `ics` to `ics1`/`ics2`, and the core `spec_coef` to both channels;
  - runs `ifilter_bank()` on both channels;
  - runs coupled SBR with a neutral centre balance (`E[1] = amp_res[1] ? 12 : 24`, `Q[1] = 12`, `add_harmonic[1] = 0`), updating the `E_prev[1]`/`Q_prev[1]` history.
- **Smooth dropout blending.** A per-frame refinement/balance fade gain (`d / 4`, where d is the distance to the nearest missing-P3 frame, looking 3 back and 3 ahead) runs in the MDCT/SBR domain, so P3 gaps fade without clicks.
- **Double-free fix.** The handle is NULLed before `NeAACDecInitHDC()`, where `output.c` had already closed it.

### Stream 1 buffering and alignment (`output.c`)

- **Off by default.** It's gated behind `nrsc5_set_enhanced_audio(st, on)`, default off, so FM and our regression builds stay bit-identical.
- **Why a separate 256-entry ring is needed.** On our captures, `hdr.latency` was 4 on both P1 and P3, so `output_align()` can't cross-align them. The Layer 1 diversity delay is about 1 AM frame / ~32 packets, or ~2 frames per Issue #487. Adding the core's 8–32 packet playback offset, the total time in the buffer exceeds the 64-slot elastic buffer, so slots are overwritten before P1 consumes them.
- **`output_push()`** joins `PACKET_HALF_FRONT` / `PACKET_HALF_BACK` in the seq-keyed slot and checks the CRC8. It copies finished, CRC-good P3 packets into a 256-entry ring, tagged with `(seq, core_packets_arrived)`.
- **`output_advance()`** matches the core's `seq == s` at stamp A against P3 entries with `A − stamp` in 16..79. That window is exactly 64 slots wide, so the 6-bit `seq` never aliases.
- **2-frame-lead stations (Issue #487).** There, a seq-only tracker aliases at `lead − 64`. A small watchdog watches the enhanced parse failure rate and shifts the window by +64 (to 80..143). On a simulated 2-frame station it locks in about 19 s and gives identical output from then on.
- **One decoder from tune-in.** One enhanced-mode decoder runs from tune-in, using the neutral CPE until P3 arrives. Re-creating FAAD2 on the first P3 packet would cause an overlap-add click and a 0.5–1.5 s bandwidth dip while the SBR header resets.

### Validation

- **Switch off:** the full FM + AM regression suite is bit-identical.
- **Switch on, on a 93 % P3 capture:**
  - P3 used in 2,421 of 2,524 frames;
  - the 0–4.5 kHz residual refinement sits −22.5 dB under the core;
  - L/R correlation 1.000, matching the core-only channel order and polarity.
- **On a thin-P3 capture:** P3 used in 653 of 1,088 frames, with 0 glitch frames after gaps.

---

## Update: two more AM steps (also in 1.5.1)

After the soft decisions, two more changes went into the AM path. Each can be switched off for A/B tests:

- **(a2) Analog-leak cancellers:** they remove the analog AM audio that leaks into the secondary and tertiary carriers.
- **(b) One channel estimate per AM frame:** it uses 16 pilots instead of 2, with a guard for sudden group fades.

Offline, on the same 63 takes of XEKAM 950:

| | Site A | Site B | Site C |
|---|---|---|---|
| P3 headers, soft decisions only | 94.0 % | 92.8 % | 69.5 % |
| P3 headers, + (a2) + (b) | **99.1 %** | **97.7 %** | **92.3 %** |

- **Noise sweep:** +1.6 dB.
- **Bit errors:** P3 bit errors fell 39 % and P1 bit errors 10 %.
- **Lock time and sync losses:** unchanged.
- **Stress tests:** a 161-recording corpus across all three stations, a burst-noise matrix, forced MA3, signal dropouts and forced MA1 ↔ MA3 mode flips all pass. The mode-flip test found one bug, now fixed: blocks stored at a mode change are decoded instead of erased.

---

## 3. AM re-lock after a lost sync (`sync.c`)

**The bug in stock nrsc5.** In `sync_process_am()`, the `cfo_wait` counter counted down in every block, including in fine sync. FM only counts it down while waiting.

So after a few seconds of noise, a lost sync found `cfo_wait` far below 0. The test that should hold the decoder and search for the block offset again never held, and AM could stay in coarse sync for good, until a retune.

**The fix** is one condition: count down only while waiting, as FM does.

```c
-    else
+    else if (st->cfo_wait > 0)
```

**The result.** On recordings with a stretch of noise, AM re-locked in 4 of 4 recordings, against 1 of 4 before. Nothing changes while sync holds, and FM is untouched.

---

## 4. Holding on to AM HD through a short gap (the app's blend)

This one is in HiDef Radio's blend (`core/src/blend.hpp`), not in nrsc5.

**The problem.** On AM, HD often drops for only 0.09–0.28 s, from a lightning crash, a passing car or a short fade. An ordinary blend answers every dropout with a full fade to analog and a slow fade back. The listener hears analog for seconds because of a gap shorter than a third of a second.

**The AM hold.** The blend looks ahead in the HD audio it has already decoded, because it plays with a delay. When it sees bad HD frames coming, it measures the gap:

- **A gap of 0.3 s or less** ("short"): it stays on the HD until the gap is close. Then it dips to analog in 50 ms, covers the gap with the analog, and comes back up in 50 ms as soon as the HD is good again.
- **A longer gap:** a real dropout, with the ordinary fade to analog.
- **Spacing:** at least 0.5 s of HD between two dips. A dip on its way back up that meets another short gap goes straight back down, instead of counting as a new dropout.

The result is that a short AM HD dropout sounds like a brief flicker instead of seconds of analog. This has been in the app since 1.4.2.
