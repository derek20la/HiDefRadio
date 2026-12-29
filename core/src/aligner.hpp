// aligner.hpp - measures how far the analog FM audio lags the HD1 audio, and how much
// louder or quieter it is.
//
// WHY THIS IS NEEDED
// A hybrid HD Radio station sends the same programme twice: as ordinary analog FM and as
// digital (HD1). Decoding the digital signal takes time - a receiver has to collect a few
// seconds of it before any audio comes out (the "interleaver", which spreads every piece of
// audio over time so a short fade can't wipe it out). So the station DELAYS its analog audio
// by the same amount (the "diversity delay"), and a car radio's two decoders come out in step:
// when the HD drops out, the radio fades to the analog and the listener hears the same
// moment of the song, not a jump.
// nrsc5 starts handing out audio sooner than a car radio's chip, so in this app the HD audio
// comes out ~2.5 s BEFORE the matching analog audio. That gap must be measured, not assumed:
// it is each station's own setting (2485 ms on most LA stations, but KLOS 95.5 runs
// 2432 ms and KDAY 93.5 ~2900 ms; some drift by tens of ms from day to day), and the
// loudness differs too (KLOS's analog was 4 dB louder than its HD). The blend (blend.hpp)
// needs both figures to switch without a skip or a jump in volume.
//
// THE IDEA IN ONE PARAGRAPH: take the last 3 s of analog audio, slide it along the HD audio
// of the last ~10 s, and at every position compute how alike the two are (a correlation
// coefficient: 1 = identical, 0 = unrelated). Where they are most alike, that's the delay.
// Doing that sample by sample would be slow, so the search is done first at low resolution
// with an FFT, then refined around the best spot.
//
// How it works
//   Both streams are put on ONE time line, counted in audio frames (44,100 Hz)
//   since the tune:
//     - analog: frame n came out of the demodulator at IQ time n * 33.75 (the
//       demodulator is time-true), so its index IS its position. (Since drift.hpp:
//       the analog audio passes through its clock correction first, which takes
//       out or adds a frame now and then so that the analog keeps the STATION's
//       time like the HD audio does; the IQ positions are corrected by the same
//       amount before they get here. With a good dongle that amount is ~0.)
//     - HD: nrsc5 hands out 2,048-frame pieces (about 46 ms of audio each) at points locked to the IQ stream
//       (output.c: 2 pieces per acquire block of 138,240 IQ samples). We know the
//       IQ position of the block we were pushing when a piece arrived, so the
//       piece's position is that block's start (exact to within one block, ~88 ms
//       with librtlsdr's default blocks); later pieces continue from there in
//       exact steps. anchorCorrection() narrows the block uncertainty to a few ms
//       from the way the pieces fall into successive blocks.
//   Both streams are kept as MONO copies at 11,025 Hz (decimated by 4) for the
//   last HIST_SECONDS, plus 10 ms energy envelopes for the loudness.
//   measure() (call it from a background thread every couple of seconds):
//     1. coarse: cross-correlate the newest 3 s of analog against the HD of the
//        same period shifted by -1 .. +6 s, at 2,756 Hz, with an FFT
//        (normalised, so the peak value is a real correlation coefficient)
//     2. fine: direct correlation at 11,025 Hz around the coarse peak, then a
//        parabola through the top 3 points -> better than one 44.1 kHz frame
//     3. loudness: energy of both streams over the aligned stretch
//   Results are collected; the reported offset is the median of the accepted
//   ones. offsetFrames = analog frame index - HD frame index for the same sound
//   (> 0 = HD is ahead). dMs = the same in real time (block uncertainty removed).
//
// Mono and 11,025 Hz are plenty: what is compared is the shape of the programme (beats,
// syllables), not its fine detail, and the two decoders' audio is processed differently
// anyway (the HD is a compressed codec, the analog has its own filters).
//
// Plain C++17, no dependencies except fmdemod.hpp's designLowpass().
#pragma once
#include <cmath>
#include <cstdint>
#include <cstddef>
#include <vector>
#include <algorithm>
#include <mutex>
#include <complex>
#include <climits>
#include "fmdemod.hpp"

namespace align {

static const int    FRAME_RATE   = 44100;
static const int    DECIM        = 4;                  // 44,100 -> 11,025 Hz history
static const int    HIST_RATE    = FRAME_RATE / DECIM;
static const int    COARSE_DECIM = 4;                  // 11,025 -> 2,756 Hz for the coarse search
static const double HIST_SECONDS = 14.0;
static const int    ENV_FRAMES   = 441;                // 10 ms energy envelope
static const double IQ_PER_FRAME = 1488375.0 / 44100.0; // 33.75 exactly
static const long long RUN_SLACK_FRAMES = 8192;        // an HD piece this far off its expected place = new run
static const double TEMPLATE_SECONDS = 3.0;            // analog stretch we look for in the HD
static const double D_MIN_SECONDS = -1.0;              // search range for the offset (real time)...
static const double D_MAX_SECONDS =  6.0;              // ... analog may lag HD by up to 6 s
static const double HINT_BEFORE_SECONDS = 0.25;        // search window around the expected value
static const double HINT_AFTER_SECONDS  = 0.35;        //   (a bit more after: the block uncertainty adds)
// Measured 2026-09-27 on KRTH, KBIG, KKGO, KYSR and KLLI: 2485 ms on every one of them
// (real time) - but KLOS runs 2432 ms, so it IS each station's choice after all (most of
// them just use the same figure). Used as the first guess; the full
// -1..+6 s search is the fallback, and the hint window (-0.25/+0.35 s) covers KLOS.
static const double EXPECTED_D_SECONDS = 2.485;
static const float  ACCEPT_CORR = 0.5f;                // below this = no match (two unrelated programmes give ~0-0.3;
                                                       // the same programme 0.9+, a heavily processed HD ~0.5-0.6)
static const float  POLARITY_MARGIN = 0.08f;           // 1.5.1: a negative peak wins only if this much stronger ...
static const float  POLARITY_RATIO  = 1.15f;           // ... and this many times as strong as the positive one
static const int    KEEP_RESULTS = 9;                  // median over the last accepted results
static const int    AGREE_FRAMES = 3;                  // two results this close = "ok" (3 frames = 0.07 ms)
static const int    JUMP_FRAMES  = 200;                // a result this far from the median = the alignment changed
static const int    NO_MATCH_AFTER = 3;                // failed attempts before we say "no match"
// Build 63 (the T2 IQ analysis, 2026-12-06): only a try that really had the HD to compare counts
// as a failure towards NO_MATCH_AFTER - at least this much of its HD stretch there (Result::hdCover),
// the same 0.5 as stationid.hpp's HD_COVER_NEEDED. On weak HD (BER 9-17 %) tries with 0-43 % of
// the HD there gave r 0.0-0.3; three of them made "no match", and 20 s later the blend called the
// HD another station's while stationid said "same station" (107.9 KWVE, 97.3 KWFN, 740 KBRT) - with
// "play it anyway" it then faded to broken, unaligned HD (740, 12-04 11:20). A try with little HD
// audio is no evidence of a mismatch: it still counts as an attempt and is retried 2 s later.
static const float  NO_MATCH_MIN_COVER = 0.5f;
// ---- Stations whose HD and analog are processed very differently (build 32, FM only) ----
// KKLQ 100.3 (2026-09-28 / 10-25, downtown LA): the same programme, but the analog goes through
// a different audio processor, so the waveforms correlate at r 0.3-0.55 only, and the peak the
// search finds wanders by up to ~125 frames (2.8 ms) from one measurement to the next - 10x a
// normal station's 0-5 frames. Two things went wrong with the rules above on such a station:
//   1. Results under ACCEPT_CORR were thrown away, although they land on the SAME offset as the
//      strong ones (within ~50 frames). Two unrelated programmes never get above r 0.11 anywhere
//      in the -1..+6 s search, so a cluster of weak results in one place is not chance: a result
//      with ACCEPT_WEAK <= r < ACCEPT_CORR is kept as a CANDIDATE, and when three candidates (or
//      strong results) of the last CAND_WINDOW attempts lie within CLUSTER_FRAMES of each other,
//      the cluster is accepted. (A second, false peak +1010 frames after the true one won a
//      measurement now and then at r 0.26-0.37, never three in a row: 128 frames keeps it out.
//      Peak-to-sidelobe ratios were tried first and do not separate the two - music repeats.)
//   2. "ok" (state 2 = the last two results within AGREE_FRAMES) lasted one measurement only,
//      and the blend needs "ok" to fade back to the HD after a dropout: on 10-25 it stayed on the
//      analog for the rest of the recording with six good results in hand. So the aligner now
//      measures the scatter of its results (the MAD around a drift line, Status::scatterFrames) and, once the scatter
//      says "this is such a station" (MAD > SCATTER_SMALL), "ok" also holds while the newest result
//      lies within TOL_PER_MAD x MAD (TOL_MIN_FRAMES ... TOL_MAX_FRAMES) of the median - the same figure
//      blend.hpp uses before it calls a moved median a re-alignment (Status::toleranceFrames).
// On a normal station (MAD 0-2 on every one measured: KRTH, KLOS, KKGO, KGGI, KDAY) the scatter
// rule is never reached and a weak result turns up only right after a sync loss, alone, so the
// behaviour is exactly as before. AM (envelope mode) is not touched: its own figures are wider.
static const float  ACCEPT_WEAK = 0.30f;               // a result at least this good is a candidate (unrelated programmes: <= 0.11)
static const int    CAND_WINDOW = 6;                   // candidates of the last this many attempts count
static const int    CAND_NEEDED = 3;                   // ... and this many in one place make a match
static const double CLOSE_MAX_SECONDS = 12.0;          // 2026-12-20: a close pair's two results at most this far apart
static const int    CLUSTER_FRAMES = 128;              // "one place" = within this of each other (2.9 ms; the false peak sits +1010)
static const int    SCATTER_SMALL = 2;                 // MAD up to this = a normal station: the old rules, unchanged
static const int    TOL_PER_MAD = 3;                   // a scattering station: tolerance = this x MAD ...
static const int    TOL_MIN_FRAMES = 64;               // ... at least this (1.5 ms: with only 2-3 results in hand the MAD
                                                       //     understates the scatter - KKLQ 10-25 #2: MAD 16, then the
                                                       //     median moved 49 frames = a needless "re-aligning" fade) ...
static const int    TOL_MAX_FRAMES = 128;              // ... and never more than this (2.9 ms)
static const double DETREND_MAX_PPM = 200.0;           // the scatter is measured around a straight line through the results
                                                       // (a clock error that drift.hpp has not taken out yet moves them steadily
                                                       // one way - that is not scatter: drifttest "no correction, 57 ppm"), but
                                                       // the line may be no steeper than a real crystal can be off: KKLQ's
                                                       // 65 frames in 2 s (740 ppm) is scatter, whatever a line says
// ---- AM (build 18): compare ENVELOPES, not waveforms ----
// On AM the analog and the HD audio of the same programme hardly correlate as waveforms
// (r 0.4-0.5 on KMZT 1260): an AM transmitter's audio processor runs the analog through a
// "phase rotator" (an all-pass network that turns asymmetric waveforms symmetric, for more
// positive-peak modulation) and the HD feed gets none of it, so the two have the same
// loudness contour but different wave shapes. The contour is what the ear times by, so on AM
// the histories hold the ENVELOPE: |audio| through two one-pole low-passes at ENV_LPF_HZ and a
// high-pass at ENV_HPF_HZ (zero mean, as the correlation expects). The corner was chosen on
// two stations (KMZT 1260 classical music, KBRT 740 speech, 2026-10-16): the lower the smoother
// the contour and the better the match - 200 Hz gave r 0.50-0.83, 30 Hz r 0.71-0.90 (waveforms:
// 0.41-0.58) - and the lag between measurements held to +-1.5 ms on a clean signal, +-2 ms
// on speech with dropouts (KBRT at its edge). That is why "agree" and "jump" are wider on AM
// (ENV_AGREE_FRAMES / ENV_JUMP_FRAMES, set with the mode) than FM's 3 / 200 frames. Finer than
// a millisecond would mean nothing there anyway: with the phase rotation, the two waveforms
// never line up exactly at any lag.
static const double ENV_LPF_HZ = 30.0, ENV_HPF_HZ = 5.0;
static const int    ENV_AGREE_FRAMES = 200;            // 4.5 ms
static const int    ENV_JUMP_FRAMES  = 800;            // 18 ms
static const float  ENV_MIN_COVER = 0.3f;              // envelopes: the HD stretch must be at least this much real audio,
static const float  ENV_MAX_GAIN_DB = 12.0f;           // and the two must be within this of each other in loudness.
                                                       // (A stretch that is mostly nrsc5's zero-filled pieces has an
                                                       // envelope that is a flat line with a step in it, and a step
                                                       // correlates with anything - seen on KMZT after a sync loss:
                                                       // "4568 ms, r 0.89, analog -21 dB" with 13 % of the HD there.
                                                       // The same programme is never 21 dB apart; blend.hpp's level
                                                       // match stops at 12 dB anyway. True matches with half the HD
                                                       // missing were seen too, so the cover rule alone stays loose.)

// ---- Tiny radix-2 FFT (complex, in place) --------------------------------------------------
// The textbook Cooley-Tukey algorithm; n must be a power of two. Only used for the coarse search,
// a few times a minute, so a simple version is fast enough.
inline void fft(std::vector<std::complex<float>> &x, bool inverse) {
    const size_t n = x.size();
    for (size_t i = 1, j = 0; i < n; i++) {               // bit-reversal permutation
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(x[i], x[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        double ang = 2 * M_PI / (double)len * (inverse ? 1 : -1);
        std::complex<float> wl((float)std::cos(ang), (float)std::sin(ang));
        for (size_t i = 0; i < n; i += len) {
            std::complex<float> w(1, 0);
            for (size_t j = 0; j < len / 2; j++) {
                std::complex<float> u = x[i + j], v = x[i + j + len / 2] * w;
                x[i + j] = u + v; x[i + j + len / 2] = u - v;
                w *= wl;
            }
        }
    }
    if (inverse) for (auto &v : x) v /= (float)n;
}

// ---- FIR low-pass + decimate, real signal, computes only the outputs it needs ---------------
class Decimator {
public:
    void init(const std::vector<float> &taps, int decim) {
        h = taps; m = decim; n = (int)h.size();
        hist.assign(2 * n, 0.f); pos = 0; phase = 0;
    }
    template <class Out> inline void push(float x, Out &&emit) {
        hist[pos] = hist[pos + n] = x;
        int start = pos + 1;
        pos = (pos + 1 == n) ? 0 : pos + 1;
        if (++phase < m) return;
        phase = 0;
        const float *w = &hist[start];                    // oldest first; h is symmetric so no reversal needed
        float a = 0;
        for (int k = 0; k < n; k++) a += h[k] * w[k];
        emit(a);
    }
private:
    std::vector<float> h, hist; int n = 0, m = 1, pos = 0, phase = 0;
};

// The envelope follower for the AM mode (one per stream): |x| -> two one-pole low-passes ->
// a one-pole high-pass.
struct EnvFollower {
    float l1 = 0, l2 = 0, hx = 0, hy = 0, a = 0, ah = 0;
    void init() {
        a = (float)(1 - std::exp(-2 * M_PI * ENV_LPF_HZ / FRAME_RATE));
        ah = (float)std::exp(-2 * M_PI * ENV_HPF_HZ / FRAME_RATE);
        l1 = l2 = hx = hy = 0;
    }
    inline float push(float x) {
        x = std::fabs(x);
        l1 += a * (x - l1); l2 += a * (l1 - l2);
        float y = l2 - hx + ah * hy; hx = l2; hy = y;
        return y;
    }
};

struct Result {
    bool  accepted = false;
    long long offsetFrames = 0;   // analog index - HD index (44.1 kHz frames), > 0 = HD ahead
    double offsetFine = 0;        // the same with its fraction of a frame (for drift.hpp's line fit)
    long long at = 0;             // time line position of the MIDDLE of the analog stretch that was compared
    int   epoch = 0;              // Status::epoch when this was measured
    float corr = 0;               // correlation coefficient at the peak (1 = identical); its strength when sign is -1
    int   sign = 1;               // 1.5.1: -1 = the HD is the analog upside down (the peak was negative)
    float gainDb = 0;             // analog loudness relative to HD (dB, > 0 = analog louder)
    float dMs = 0;                // offset in real time, ms (block uncertainty removed)
    bool  usedHint = false;       // searched only around the remembered value
    float hdCover = 0;            // how much of the HD stretch that was searched held real audio
                                  // (0 ... 1; the rest was missing or zero-filled by nrsc5). A failed
                                  // attempt only says "these are two different programmes" when the HD
                                  // was really there - stationid.hpp looks at this before it believes one.
    float analogDb = -99, hdDb = -99;   // 1.5.2: the loudness of the compared analog and of the searched HD
                                  // (its real audio), dBFS; set on failed attempts too (mismatch.hpp)
    bool  weak = false;           // r was below ACCEPT_CORR (a candidate; see ACCEPT_WEAK). With
                                  // `accepted` it was accepted as part of a cluster of `cluster` results.
    int   cluster = 0;            // candidates in one place at this measurement (0 = not looked at)
};

struct Status {
    int   state = 0;              // 0 waiting for audio, 1 measuring, 2 ok, 3 no match
    int   attempts = 0, accepted = 0;
    int   jumps = 0;              // times the alignment changed (after sync losses)
    int   epoch = 0;              // counts every fresh start of the offsets (HD re-anchored, or a jump):
                                  // offsets of different epochs can't be compared (drift.hpp)
    long long offsetFrames = 0;   // median of the accepted results (content offset)
    float dMs = 0;                // ... in real time, ms
    float corr = 0;               // latest accepted correlation
    float lastCorr = 0;           // latest try's, accepted or not (the details' "no match" line)
    bool  inverted = false;       // 1.5.1: the accepted results say the HD's polarity is the analog's opposite
                                  // (blend.hpp then inverts the HD); measured anew on every tune
    float gainDb = 0;             // median analog-vs-HD loudness, dB
    long long hdFrames = 0;       // HD1 frames received since the tune
    long long analogFrames = 0;   // analog frames received since the tune
    int   scatterFrames = 0;      // how much the accepted results scatter around their median (the MAD,
                                  // frames): 0-2 on a normal station, 5-40 on one processed differently
    int   toleranceFrames = 0;    // how far a result (or the blend's offset) may sit from the median and
                                  // still count as the same alignment: AGREE_FRAMES (or AM's) while the
                                  // scatter is small, TOL_PER_MAD x MAD up to TOL_MAX_FRAMES otherwise
    // 2026-12-20, the "close pair" (FM only): the last two accepted STRONG results (r >= ACCEPT_CORR, not
    // weak) of one epoch lie within CLUSTER_FRAMES of each other and at most CLOSE_MAX_SECONDS apart. On a
    // station whose delay drifts (104.5 XHLTN: ~1 ms per measurement) "ok" (3 frames) is reached only by
    // luck; this is enough for blend.hpp's early first blend and its silent re-base. The +1010-frame
    // false peak can't pair with the true one (1010 > 128), and unrelated audio never reaches r 0.5.
    bool  closePair = false;
    long long closeOffset = 0;    // ... the newer of the two
    int   closeEpoch = -1;        // ... and its epoch: only valid while this equals `epoch`
};

class Aligner {
public:
    Aligner() { reset(); }

    void reset() {
        std::lock_guard<std::mutex> lock(m_);
        histLen_ = (size_t)(HIST_SECONDS * HIST_RATE);
        histA_.assign(histLen_, 0.f); histH_.assign(histLen_, 0.f);
        envLen_ = (size_t)(HIST_SECONDS * FRAME_RATE / ENV_FRAMES) + 2;
        envA_.assign(envLen_, 0.f); envH_.assign(envLen_, 0.f);
        decA_.init(histTaps(), DECIM); decH_.init(histTaps(), DECIM);
        aNext_ = 0; hdNext_ = 0; hdValidFrom_ = 0; hdEver_ = false;
        hdRun_ = false; hdRunFrames_ = 0; hdAnchor_ = 0; hdLower_ = LLONG_MIN; hdUpper_ = LLONG_MAX;
        hdFirstBlockLen_ = 0;
        envAccA_ = envAccH_ = 0; envCntA_ = envCntH_ = 0;
        results_.clear(); cands_.clear(); status_ = Status(); nextTryFrame_ = 0; failures_ = 0;
        haveStrong_ = false;
        status_.toleranceFrames = agreeFrames_;
        hintFrames_ = (long long)(EXPECTED_D_SECONDS * FRAME_RATE); hintFailed_ = false;
        envFa_.init(); envFh_.init();
    }

    // AM (build 18): compare envelopes instead of waveforms, with the wider "agree" / "jump"
    // figures (see ENV_* above). Call right after reset(), before any audio. Off = FM, as ever.
    void setEnvelopeMode(bool on) {
        std::lock_guard<std::mutex> lock(m_);
        envMode_ = on;
        agreeFrames_ = on ? ENV_AGREE_FRAMES : AGREE_FRAMES;
        jumpFrames_ = on ? ENV_JUMP_FRAMES : JUMP_FRAMES;
        status_.toleranceFrames = agreeFrames_;
        envFa_.init(); envFh_.init();
    }

    // Expected real-time offset (frames) to search around first, or LLONG_MIN = full search.
    void setHint(long long dFrames) {
        std::lock_guard<std::mutex> lock(m_);
        hintFrames_ = dFrames; hintFailed_ = false;
    }

    // Streaming thread: the analog audio as it goes into the analog ring (mono, 44.1 kHz,
    // same scale as the HD audio: 1.0 = full scale).
    // Returns the time line position of the NEXT analog frame (= frames received so far).
    long long pushAnalog(const float *mono, size_t n) {
        std::lock_guard<std::mutex> lock(m_);
        for (size_t i = 0; i < n; i++) {
            float v = mono[i];
            decA_.push(envMode_ ? envFa_.push(v) : v, [this](float d) { histA_[(size_t)(aNext_ / DECIM) % histLen_] = d; });
            envAccA_ += v * v;
            if (++envCntA_ == ENV_FRAMES) {
                envA_[(size_t)(aNext_ / ENV_FRAMES) % envLen_] = envAccA_ / ENV_FRAMES;
                envAccA_ = 0; envCntA_ = 0;
            }
            aNext_++;
        }
        status_.analogFrames = aNext_;
        return aNext_;
    }

    // Streaming thread: one HD1 audio piece from nrsc5 (16-bit stereo interleaved, `count`
    // values), received while we were pushing the IQ block that starts at time line
    // position `blockStart` and is `blockLen` frames long. (The caller converts: IQ
    // samples since the tune / 33.75, minus the frames drift.hpp's clock correction has
    // taken out of the analog audio so far - so the HD pieces are anchored on the same
    // time line the analog frames are counted on.)
    // Returns the piece's position on the time line (the frame index of its first
    // frame) - the blend keeps the HD audio in a ring indexed by the same numbers.
    long long pushHd(const int16_t *stereo, size_t count, long long blockStart, long long blockLen) {
        std::lock_guard<std::mutex> lock(m_);
        // Where should this piece sit on the time line? The true position of the run's
        // first piece is somewhere in its block [anchor, anchor + firstBlockLen), so the
        // expected position of this piece is within (blockStart - firstBlockLen, blockStart + blockLen).
        long long expected = hdAnchor_ + hdRunFrames_;
        bool fits = hdRun_ && expected > blockStart - hdFirstBlockLen_ - RUN_SLACK_FRAMES
                            && expected < blockStart + blockLen + RUN_SLACK_FRAMES;
        if (!fits) {
            // A new run (first audio, or audio back after a sync loss): anchor it at the
            // start of the current block, rounded to the decimation grid.
            hdAnchor_ = std::max(blockStart / DECIM * DECIM, hdNext_ / DECIM * DECIM);
            hdFirstBlockLen_ = blockLen;
            hdRunFrames_ = 0; hdRun_ = true;
            hdLower_ = LLONG_MIN; hdUpper_ = LLONG_MAX;
            // Zero-fill the gap so no old audio is mistaken for current audio.
            long long from = std::max(hdNext_, hdAnchor_ - (long long)(histLen_ * DECIM));
            for (long long f = from; f < hdAnchor_; f += DECIM) histH_[(size_t)(f / DECIM) % histLen_] = 0.f;
            for (long long f = from / ENV_FRAMES * ENV_FRAMES; f < hdAnchor_; f += ENV_FRAMES)
                envH_[(size_t)(f / ENV_FRAMES) % envLen_] = 0.f;
            hdNext_ = hdAnchor_;
            // Only THIS run's audio can be compared with the analog: what came before the
            // anchor is the gap just filled with zeros, and before that a run that sat
            // somewhere else on the time line. (An earlier version did this for the very
            // first run only, and measure() counted its tries against the zeros as
            // failures - three of them and the verdict was "no match", seconds before the
            // new run had enough audio to be measured at all. It rarely mattered, because
            // a new run was rare. Since hdsearch.hpp rests the HD search, every look after
            // a rest starts one.)
            hdValidFrom_ = hdAnchor_;
            if (!hdEver_) hdEver_ = true;
            else {
                // Audio is back after an outage: the HD stream is anchored afresh, so the
                // content offset changes - old results no longer apply. (The real-time
                // figure stays the same, and the expected value is kept as the hint.)
                results_.clear(); cands_.clear(); failures_ = 0; status_.epoch++;
                if (status_.state == 2) status_.state = 1;
                nextTryFrame_ = aNext_;
            }
            envAccH_ = 0; envCntH_ = 0;
            decH_.init(histTaps(), DECIM);
            envFh_.init();
        }
        // Narrow down the block uncertainty: the run's true start E0 = E_k - framesSoFar lies in
        // [blockStart_k - framesSoFar, blockStart_k + blockLen_k - framesSoFar) for every piece k.
        hdLower_ = std::max(hdLower_, blockStart - hdRunFrames_);
        hdUpper_ = std::min(hdUpper_, blockStart + blockLen - hdRunFrames_);
        long long index = hdNext_;
        size_t frames = count / 2;
        for (size_t i = 0; i < frames; i++) {
            float v = (stereo[2 * i] + stereo[2 * i + 1]) * (0.5f / 32768.0f);
            decH_.push(envMode_ ? envFh_.push(v) : v, [this](float d) { histH_[(size_t)(hdNext_ / DECIM) % histLen_] = d; });
            envAccH_ += v * v;
            if (++envCntH_ == ENV_FRAMES) {
                envH_[(size_t)(hdNext_ / ENV_FRAMES) % envLen_] = envAccH_ / ENV_FRAMES;
                envAccH_ = 0; envCntH_ = 0;
            }
            hdNext_++;
        }
        hdRunFrames_ += (long long)frames;
        long long oldest = hdNext_ - (long long)(histLen_ * DECIM) + DECIM;
        if (hdValidFrom_ < oldest) hdValidFrom_ = oldest;
        status_.hdFrames += (long long)frames;
        return index;
    }

    // The demodulator was switched on while the stream was already running
    // (Digital only -> Auto): the analog time line must stay in step with the IQ
    // time line (frame n = IQ time n * 33.75), so jump the analog counter to `frame`.
    // The history in between is zero (nothing was received) - measure() only uses
    // the newest 3 s of analog, so 3 s later everything is fresh again.
    void skipAnalogTo(long long frame) {
        std::lock_guard<std::mutex> lock(m_);
        if (frame <= aNext_) return;
        long long from = std::max(aNext_, frame - (long long)(histLen_ * DECIM));
        for (long long f = from; f < frame; f += DECIM) histA_[(size_t)(f / DECIM) % histLen_] = 0.f;
        for (long long f = from / ENV_FRAMES * ENV_FRAMES; f < frame; f += ENV_FRAMES)
            envA_[(size_t)(f / ENV_FRAMES) % envLen_] = 0.f;
        aNext_ = frame / DECIM * DECIM;
        envAccA_ = 0; envCntA_ = 0;
        decA_.init(histTaps(), DECIM);
        envFa_.init();
        nextTryFrame_ = aNext_ + (long long)(TEMPLATE_SECONDS * FRAME_RATE);
        status_.analogFrames = aNext_;
        // The analog frames are numbered afresh from here (the demodulator's own delay, ~20
        // frames, is no longer in the numbers), so offsets measured before the gap can't be
        // compared with the ones to come: start over, like after a re-anchored HD run.
        results_.clear(); cands_.clear(); failures_ = 0; status_.epoch++;
        if (status_.state == 2) status_.state = 1;
    }

    Status status() const {
        std::lock_guard<std::mutex> lock(m_);
        return status_;
    }

    // Background thread: try a measurement if it's time and there is enough audio.
    // Returns true when a measurement was made (accepted or not) -> caller may log it.
    bool measure(Result &out) {
        float analogDb = -99, hdDb = -99;
        if (!attempt(out, analogDb, hdDb)) return false;
        out.analogDb = analogDb; out.hdDb = hdDb;
        return true;
    }

private:
    bool attempt(Result &out, float &analogDb, float &hdDb) {
        std::vector<float> tmpl, region, envA, envH;
        long long a0, s0, corr;
        bool usedHint = false;
        float cover = 0;                                    // see Result::hdCover
        {
            std::lock_guard<std::mutex> lock(m_);
            const long long La = (long long)(TEMPLATE_SECONDS * FRAME_RATE);
            if (aNext_ < La || !hdEver_) { status_.state = 0; return false; }
            if (aNext_ < nextTryFrame_) return false;
            if (status_.state == 0) status_.state = 1;
            a0 = aNext_ - La;
            double dMinFr, dMaxFr;
            if (hintFrames_ != LLONG_MIN && !hintFailed_) {
                dMinFr = hintFrames_ - HINT_BEFORE_SECONDS * FRAME_RATE;
                dMaxFr = hintFrames_ + HINT_AFTER_SECONDS * FRAME_RATE;
                usedHint = true;
            } else {
                dMinFr = D_MIN_SECONDS * FRAME_RATE; dMaxFr = D_MAX_SECONDS * FRAME_RATE;
            }
            // HD region that could hold the template's sound: [a0 - dMax, a0 + La - dMin)
            long long r0 = (long long)(a0 - dMaxFr), r1 = (long long)(a0 + La - dMinFr);
            long long v0 = std::max(r0, hdValidFrom_), v1 = std::min(r1, hdNext_);
            v0 = (v0 + DECIM - 1) / DECIM * DECIM; v1 = v1 / DECIM * DECIM;
            if (v1 - v0 < La + (long long)(0.3 * FRAME_RATE)) {          // not enough HD yet: try again in 1 s
                nextTryFrame_ = aNext_ + FRAME_RATE;
                return false;
            }
            s0 = v0;
            tmpl.resize((size_t)(La / DECIM)); region.resize((size_t)((v1 - v0) / DECIM));
            for (size_t i = 0; i < tmpl.size(); i++) tmpl[i] = histA_[(size_t)(a0 / DECIM + i) % histLen_];
            for (size_t i = 0; i < region.size(); i++) region[i] = histH_[(size_t)(s0 / DECIM + i) % histLen_];
            envA = envA_; envH = envH_;
            corr = anchorCorrection();
            // How much of the HD stretch [v0, v1) is real audio? (10 ms pieces whose
            // energy is exactly zero are ones nrsc5 filled in, or that never came.)
            long long bins = 0, live = 0;
            double sumA = 0, sumH = 0; long long binsA = 0;     // 1.5.2: the levels, before any match is looked for
            for (long long f = v0 / ENV_FRAMES * ENV_FRAMES; f + ENV_FRAMES <= v1; f += ENV_FRAMES, bins++)
                if (const float e = envH_[(size_t)(f / ENV_FRAMES) % envLen_]; e > 0.f) { live++; sumH += e; }
            for (long long f = a0; f + ENV_FRAMES <= a0 + La; f += ENV_FRAMES, binsA++)
                sumA += envA_[(size_t)(f / ENV_FRAMES) % envLen_];
            if (sumA > 0) analogDb = (float)(10.0 * std::log10(sumA / (double)binsA));
            if (sumH > 0) hdDb = (float)(10.0 * std::log10(sumH / (double)live));
            cover = bins > 0 ? (float)live / (float)bins : 0.f;
        }
        // ---- 1. coarse: 2,756 Hz, FFT cross-correlation, normalised ----
        // (Correlating at every lag costs template length x lags multiplications; via the FFT
        // it is three transforms - the "multiply the spectra" trick. 2,756 Hz keeps it small:
        // the 1.35 kHz low-pass in decimate() leaves enough of the programme to find it.)
        std::vector<float> ct = decimate(tmpl, COARSE_DECIM), cr = decimate(region, COARSE_DECIM);
        float rCoarse = 0, rNeg = 0; long long kCoarse = 0, kNeg = 0;
        if (!bestLag(ct, cr, 0, (long long)cr.size() - (long long)ct.size(), rCoarse, kCoarse, true, 1, &rNeg, &kNeg))
            return finish(out, 0, 0.0, a0, 0.f, corr, false, usedHint, 0.f, cover);
        // 1.5.1 (the polarity fix, 2026-12-11): some stations' HD comes out with the opposite
        // polarity to their analog - KIOZ 105.3, KyXy 96.5, KWFN 97.3 in San Diego: r -0.83 ... -0.98
        // on the mono sum AND the stereo side, while the 20 LA stations output.c's fix was measured on,
        // and other SD stations, give +0.85 ... +0.97. (Most likely the station's FM composite
        // polarity: inverting it inverts L+R and L-R alike.) So FM also looks for the strongest
        // NEGATIVE peak, and takes it only when it clearly beats the positive one - by POLARITY_MARGIN
        // and by the factor POLARITY_RATIO (a processed station's phase rotators can give nearly equal
        // + and - peaks a few ms apart; the positive one wins those, as before). AM compares loudness
        // envelopes, which have no sign: unchanged. The blend inverts the HD when the sign is -1.
        int sign = 1;
        if (!envMode_ && rNeg >= std::max(rCoarse + POLARITY_MARGIN, rCoarse * POLARITY_RATIO)) { sign = -1; kCoarse = kNeg; }
        // ---- 2. fine: 11,025 Hz, direct, +-6 coarse steps around the peak ----
        long long kMid = kCoarse * COARSE_DECIM, span = 6 * COARSE_DECIM;
        long long kMax = (long long)region.size() - (long long)tmpl.size();
        long long kLo = std::max(0LL, kMid - span), kHi = std::min(kMax, kMid + span);
        float rFine = 0; long long kFine = 0;                // rFine: the strength (sign x r)
        if (!bestLag(tmpl, region, kLo, kHi, rFine, kFine, false, sign))
            return finish(out, 0, 0.0, a0, 0.f, corr, false, usedHint, 0.f, cover);
        // Parabola through the three points around the peak -> fraction of a sample.
        double frac = 0;
        if (kFine > kLo && kFine < kHi) {
            double ym = sign * corrAt(tmpl, region, kFine - 1), y0 = rFine, yp = sign * corrAt(tmpl, region, kFine + 1);
            double den = ym - 2 * y0 + yp;
            if (den < 0) frac = 0.5 * (ym - yp) / den;
            frac = std::max(-0.5, std::min(0.5, frac));
        }
        // template sample i (frame a0 + i*DECIM) matches HD sample kFine + i (frame s0 + (kFine + i)*DECIM)
        double offsetFine = (double)(a0 - s0) - (kFine + frac) * DECIM;
        long long offsetFrames = a0 - s0 - (long long)std::llround((kFine + frac) * DECIM);
        // ---- 3. loudness over the aligned stretch (10 ms energies, full band) ----
        // (10 ms bins where the HD is exactly silent are dropouts nrsc5 filled with
        // zeros - they'd make the analog look louder than it is, so skip them.)
        double ea = 0, eh = 0;
        long long envN = (long long)envH.size();
        for (long long f = a0; f + ENV_FRAMES <= a0 + (long long)tmpl.size() * DECIM; f += ENV_FRAMES) {
            long long fh = f - offsetFrames;
            float h = envH[(size_t)((((fh / ENV_FRAMES) % envN) + envN) % envN)];
            if (h <= 0.f) continue;
            ea += envA[(size_t)((f / ENV_FRAMES) % envN)];
            eh += h;
        }
        float gainDb = (ea > 0 && eh > 0) ? (float)(10.0 * std::log10(ea / eh)) : 0.f;
        const bool accepted = rFine >= ACCEPT_CORR && (!envMode_ || (cover >= ENV_MIN_COVER && std::fabs(gainDb) <= ENV_MAX_GAIN_DB));
        // FM only: not good enough on its own, but good enough to count towards a cluster (ACCEPT_WEAK).
        const bool weak = !envMode_ && !accepted && rFine >= ACCEPT_WEAK;
        return finish(out, offsetFrames, offsetFine, a0, rFine, corr, accepted, usedHint, gainDb, cover, weak, sign);
    }

    static std::vector<float> histTaps() { return fm::designLowpass(FRAME_RATE, 4200, 5400, 45); }

    // Estimated error of the HD anchor (frames): true run start = anchor + correction.
    long long anchorCorrection() const {   // call with m_ held
        if (!hdRun_ || hdLower_ == LLONG_MIN || hdUpper_ == LLONG_MAX) return 0;
        long long lo = std::max(hdLower_, hdAnchor_), hi = std::max(lo, hdUpper_);
        return (lo + hi) / 2 - hdAnchor_;
    }

    bool finish(Result &out, long long offsetFrames, double offsetFine, long long a0, float r, long long corr,
                bool accepted, bool usedHint, float gainDb, float cover, bool weak = false, int sign = 1) {
        std::lock_guard<std::mutex> lock(m_);
        status_.attempts++;
        status_.lastCorr = r;
        out = Result();
        out.accepted = accepted; out.corr = r; out.offsetFrames = offsetFrames; out.gainDb = gainDb;
        out.sign = sign;
        out.offsetFine = offsetFine;
        out.at = a0 + (long long)(TEMPLATE_SECONDS * FRAME_RATE) / 2;
        out.dMs = (float)((offsetFrames - corr) * 1000.0 / FRAME_RATE);
        out.usedHint = usedHint;
        out.hdCover = cover;
        out.weak = weak;
        // ---- (build 32) weak results: a candidate, and maybe the third of a cluster ----
        // Every strong or weak result of the current epoch goes on the candidate list; only the
        // last CAND_WINDOW attempts' worth is kept. A weak result is accepted when CAND_NEEDED
        // candidates fall within CLUSTER_FRAMES of each other in a window that contains it; the
        // cluster's weak members (the strong ones are in results_ already) then join results_ in
        // time order, so the median and the scatter are the cluster's. A strong result is handled
        // exactly as before - the list is only looked at when a weak one comes in.
        std::vector<Result> joining;                             // earlier cluster members not yet in results_
        if (accepted || weak) {
            out.epoch = status_.epoch;
            Cand c; c.res = out; c.attempt = status_.attempts; c.inResults = accepted;
            cands_.push_back(c);
        }
        while (!cands_.empty() && cands_.front().attempt <= status_.attempts - CAND_WINDOW) cands_.erase(cands_.begin());
        if (weak) {
            // The window of CLUSTER_FRAMES that holds the most candidates and the newest one.
            int best = 0; long long bestLo = 0;
            for (const Cand &a : cands_) {
                long long lo = a.res.offsetFrames;
                if (a.res.sign != sign) continue;                // 1.5.1: a cluster has one polarity
                if (offsetFrames < lo || offsetFrames > lo + CLUSTER_FRAMES) continue;
                int n = 0;
                for (const Cand &b : cands_) if (b.res.sign == sign && b.res.offsetFrames >= lo && b.res.offsetFrames <= lo + CLUSTER_FRAMES) n++;
                if (n > best) { best = n; bestLo = lo; }
            }
            out.cluster = best;
            if (best >= CAND_NEEDED) {
                accepted = true; out.accepted = true;
                cands_.back().inResults = true;                  // the newest = out, pushed below
                for (size_t i = 0; i + 1 < cands_.size(); i++) {
                    Cand &a = cands_[i];
                    if (!a.inResults && a.res.sign == sign && a.res.offsetFrames >= bestLo && a.res.offsetFrames <= bestLo + CLUSTER_FRAMES) {
                        a.inResults = true;
                        joining.push_back(a.res);                // in time order
                    }
                }
            }
        }
        if (accepted) {
            status_.accepted++;
            status_.corr = r;
            // After a sync loss nrsc5 can line its output up differently (seen: exactly
            // one 2,048-frame piece later) -> the old results are wrong now, start over.
            // (A cluster is judged by its middle member.)
            long long judge = offsetFrames;
            if (!joining.empty()) {
                std::vector<long long> jo; for (const Result &q : joining) jo.push_back(q.offsetFrames);
                jo.push_back(offsetFrames);
                std::sort(jo.begin(), jo.end()); judge = jo[jo.size() / 2];
            }
            // 1.5.1: a result of the other polarity is a different alignment too - start over the same way.
            if (!results_.empty() && (std::llabs(judge - status_.offsetFrames) > jumpFrames_ || (sign < 0) != status_.inverted)) {
                results_.clear();
                status_.jumps++; status_.epoch++;
                // The candidate list starts over too - with this cluster, which belongs to the new epoch.
                std::vector<Cand> keep;
                for (Cand &a : cands_) if (a.inResults && (a.res.at == out.at || std::llabs(a.res.offsetFrames - judge) <= CLUSTER_FRAMES))
                    { a.res.epoch = status_.epoch; keep.push_back(a); }
                cands_ = keep;
                for (Result &q : joining) q.epoch = status_.epoch;
            }
            for (const Result &q : joining) results_.push_back(q);
            status_.inverted = sign < 0;
            out.epoch = status_.epoch;
            results_.push_back(out);
            while (results_.size() > (size_t)KEEP_RESULTS) results_.erase(results_.begin());
            std::vector<long long> offs; std::vector<float> gains;
            for (const Result &q : results_) { offs.push_back(q.offsetFrames); gains.push_back(q.gainDb); }
            std::sort(offs.begin(), offs.end()); std::sort(gains.begin(), gains.end());
            status_.offsetFrames = offs[offs.size() / 2];
            status_.gainDb = gains[gains.size() / 2];
            status_.dMs = (float)((status_.offsetFrames - corr) * 1000.0 / FRAME_RATE);
            status_.scatterFrames = scatter();
            // The tolerance that goes with it (blend.hpp uses it too): the plain "agree" figure
            // while the scatter is small (every normal station), TOL_PER_MAD x MAD (clamped) above that.
            const bool scattering = !envMode_ && status_.scatterFrames > SCATTER_SMALL;
            status_.toleranceFrames = scattering ? std::max(TOL_MIN_FRAMES, std::min(TOL_MAX_FRAMES, TOL_PER_MAD * status_.scatterFrames)) : agreeFrames_;
            size_t n = results_.size();
            bool agree = n >= 2 && std::llabs(results_[n - 1].offsetFrames - results_[n - 2].offsetFrames) <= agreeFrames_;
            // (build 32) On a scattering station "ok" holds while the newest result sits within
            // the tolerance of the median; a freshly accepted cluster is an agreement by itself.
            if (scattering && std::llabs(offsetFrames - status_.offsetFrames) <= status_.toleranceFrames) agree = true;
            if (!joining.empty()) agree = true;
            status_.state = agree ? 2 : 1;
            // 2026-12-20, the close pair (see Status::closePair): FM, strong results only.
            if (!envMode_ && !weak) {
                const bool close = haveStrong_ && lastStrong_.epoch == out.epoch && lastStrong_.sign == out.sign
                                   && std::llabs(out.offsetFrames - lastStrong_.offsetFrames) <= CLUSTER_FRAMES
                                   && out.at - lastStrong_.at <= (long long)(CLOSE_MAX_SECONDS * FRAME_RATE);
                status_.closePair = close;
                status_.closeOffset = close ? out.offsetFrames : 0;
                status_.closeEpoch = close ? out.epoch : -1;
                lastStrong_ = out; haveStrong_ = true;
            }
            // Re-measure every 5 s - but confirm a first result after 1 s already (the
            // blend waits for two agreeing results, so this gets the HD in ~4 s sooner).
            nextTryFrame_ = aNext_ + (results_.size() < 2 ? 1 : 5) * FRAME_RATE;
            hintFrames_ = (long long)std::llround(status_.dMs * FRAME_RATE / 1000.0); // search near it next time
            hintFailed_ = false; failures_ = 0;
        } else {
            if (usedHint) hintFailed_ = true;                        // next time: the full search
            if (cover >= NO_MATCH_MIN_COVER) failures_++;            // build 63: little HD = no evidence
            if (status_.state != 2) status_.state = (results_.empty() && failures_ >= NO_MATCH_AFTER) ? 3 : 1;
            nextTryFrame_ = aNext_ + 2 * FRAME_RATE;                 // keep trying every 2 s
        }
        return true;
    }

    // (build 32) How much results_ scatter, in frames: the MAD (median distance from the median)
    // of their distances from a least-squares line through them, the line's slope limited to
    // +-DETREND_MAX_PPM. 0-2 frames on a normal station, 5-40 on KKLQ. Call with m_ held.
    int scatter() const {
        const size_t n = results_.size();
        if (n < 2) return 0;
        double ma = 0, mo = 0;
        for (const Result &q : results_) { ma += (double)q.at; mo += (double)q.offsetFrames; }
        ma /= n; mo /= n;
        double sxy = 0, sxx = 0;
        for (const Result &q : results_) { double x = q.at - ma; sxy += x * (q.offsetFrames - mo); sxx += x * x; }
        double slope = sxx > 0 ? sxy / sxx : 0.0;
        const double cap = DETREND_MAX_PPM * 1e-6;
        slope = std::max(-cap, std::min(cap, slope));
        std::vector<double> res;
        for (const Result &q : results_) res.push_back(q.offsetFrames - (mo + slope * (q.at - ma)));
        std::sort(res.begin(), res.end());
        double med = n % 2 ? res[n / 2] : 0.5 * (res[n / 2 - 1] + res[n / 2]);
        std::vector<double> dev;
        for (double v : res) dev.push_back(std::fabs(v - med));
        std::sort(dev.begin(), dev.end());
        double mad = n % 2 ? dev[n / 2] : 0.5 * (dev[n / 2 - 1] + dev[n / 2]);
        return (int)std::lround(mad);
    }

    static std::vector<float> decimate(const std::vector<float> &x, int m) {
        Decimator d; d.init(fm::designLowpass(HIST_RATE, 1000, 1350, 40), m);
        std::vector<float> out; out.reserve(x.size() / m + 1);
        for (float v : x) d.push(v, [&out](float y) { out.push_back(y); });
        return out;
    }

    // Normalised correlation of template t at lag k inside s: sum(t*s) / sqrt(sum(t^2) * sum(s^2)).
    // Dividing by the energies makes it independent of loudness: 1 = the same shape.
    static double corrAt(const std::vector<float> &t, const std::vector<float> &s, long long k) {
        double num = 0, et = 0, es = 0;
        for (size_t i = 0; i < t.size(); i++) {
            double a = t[i], b = s[(size_t)k + i];
            num += a * b; et += a * a; es += b * b;
        }
        return (et > 0 && es > 0) ? num / std::sqrt(et * es) : 0.0;
    }

    // Best lag in [kLo, kHi]; FFT-based when `useFft`, direct otherwise. Returns false if impossible.
    // `sign` -1 (1.5.1, the polarity fix): the most NEGATIVE r instead, returned as its strength -r.
    // `rNeg` / `kNeg` (FFT only): also the most negative r over the same lags (as its strength -r).
    static bool bestLag(const std::vector<float> &t, const std::vector<float> &s, long long kLo, long long kHi,
                        float &rBest, long long &kBest, bool useFft, int sign = 1,
                        float *rNeg = nullptr, long long *kNeg = nullptr) {
        if (t.empty() || kHi < kLo || (long long)s.size() < (long long)t.size() + kHi) return false;
        rBest = -2.f; kBest = kLo;
        if (rNeg) { *rNeg = -2.f; *kNeg = kLo; }
        if (!useFft) {
            for (long long k = kLo; k <= kHi; k++) {
                double r = sign * corrAt(t, s, k);
                if (r > rBest) { rBest = (float)r; kBest = k; }
            }
            return true;
        }
        size_t n = 1; while (n < t.size() + s.size()) n <<= 1;
        std::vector<std::complex<float>> ft(n), fs(n);
        double et = 0;
        for (size_t i = 0; i < t.size(); i++) { ft[i] = t[i]; et += (double)t[i] * t[i]; }
        for (size_t i = 0; i < s.size(); i++) fs[i] = s[i];
        fft(ft, false); fft(fs, false);
        for (size_t i = 0; i < n; i++) ft[i] = std::conj(ft[i]) * fs[i];   // corr[k] = sum_i t[i] s[i+k]
        fft(ft, true);
        // running energy of s over windows of t.size()
        std::vector<double> ps(s.size() + 1, 0.0);
        for (size_t i = 0; i < s.size(); i++) ps[i + 1] = ps[i] + (double)s[i] * s[i];
        for (long long k = kLo; k <= kHi; k++) {
            double es = ps[(size_t)k + t.size()] - ps[(size_t)k];
            double r = (et > 0 && es > 1e-6 * et) ? ft[(size_t)k].real() / std::sqrt(et * es) : 0.0;
            if (r > rBest) { rBest = (float)r; kBest = k; }
            if (rNeg && -r > *rNeg) { *rNeg = (float)-r; *kNeg = k; }
        }
        return true;
    }

    mutable std::mutex m_;
    size_t histLen_ = 0, envLen_ = 0;
    std::vector<float> histA_, histH_, envA_, envH_;
    Decimator decA_, decH_;
    long long aNext_ = 0;                  // analog frames received (= next frame's time line position)
    long long hdNext_ = 0, hdValidFrom_ = 0; bool hdEver_ = false;
    bool hdRun_ = false; long long hdRunFrames_ = 0, hdAnchor_ = 0, hdLower_ = 0, hdUpper_ = 0, hdFirstBlockLen_ = 0;
    float envAccA_ = 0, envAccH_ = 0; int envCntA_ = 0, envCntH_ = 0;
    std::vector<Result> results_; Status status_;
    Result lastStrong_; bool haveStrong_ = false;           // 2026-12-20: the last strong accepted result (the close pair)
    struct Cand { Result res; int attempt = 0; bool inResults = false; };   // see finish(): weak results
    std::vector<Cand> cands_;
    long long nextTryFrame_ = 0; int failures_ = 0;
    long long hintFrames_ = LLONG_MIN; bool hintFailed_ = false;
    bool envMode_ = false; EnvFollower envFa_, envFh_;                  // AM: envelopes (setEnvelopeMode)
    int agreeFrames_ = AGREE_FRAMES, jumpFrames_ = JUMP_FRAMES;
};

} // namespace align
