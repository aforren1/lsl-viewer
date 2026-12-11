# LSL Stream Viewer — Design Brief

Cross-platform desktop app for visualising Lab Streaming Layer streams in real time.
Stack: **SDL3 + SDL_GPU · Dear ImGui (docking) · ImPlot · liblsl C++ API**.
Target: Windows / macOS (incl. Apple Silicon) / Linux. C++20.

> This is the original design brief. The architecture, ring-buffer, decimation, and
> invariant sections below still describe the shipping code. The feature checklist near the
> end has since been fully implemented; it is kept as a record of the original plan. For the
> current file layout see [docs/technical/building.md](docs/technical/building.md); the source of truth is the code.

---

## Files in this repo

The signal path lives in single-header modules under `src/` (each documented in
[docs/technical/building.md](docs/technical/building.md)). The load-bearing ones for this brief:

| File | Notes |
|------|-------|
| `src/hf_stream_source.hpp` | High-frequency producer: `InterleavedRing` + `MinMaxSummary`, `pull_chunk_multiplexed` |
| `src/magic_ring_buffer.hpp` | Cross-platform mirrored ring + `InterleavedRing` SPSC |
| `src/minmax_summary.hpp` | Incremental absolute-indexed min/max for shimmer-free decimation |
| `src/drift_map.hpp` | Sample index to display time: dropout gaps + drift correction (no LSL dependency) |
| `src/main.cpp` | SDL3/GPU loop, stream browser, all plot paths (time series / spectrum / spectrogram / ERP) |

---

## Architecture

### Data flow

```
LSL network
    │
    └─ producer thread (one per stream)
           pull_chunk_multiplexed → preallocated flat float buffer
           ring.write(buf, n)          ← single memcpy into InterleavedRing
           summary.append(buf, n)      ← fold into MinMaxSummary (cache-hot)
                │
                ▼
         InterleavedRing          MinMaxSummary
         (magic ring buffer)      (fixed-grid min/max bins)
                │                        │
                └──────────┬─────────────┘
                           ▼
                    render thread (vsync)
                    MinMaxSummary::read() → PlotShaded   (normal view)
                    InterleavedRing::recent()             (zoomed-in / FFT)
                    analysis thread → FFT scratch → ImPlot (spectrogram)
```

### Ring buffer — `magic_ring_buffer.hpp`

`MagicRingBuffer` maps the same physical pages twice, contiguously in virtual memory,
so any read or write of ≤ `bytes()` starting anywhere in `[0, bytes())` is
always contiguous — no wrap branch, no split memcpy.

`InterleavedRing` builds typed SPSC semantics on top:
- Layout: sample-major interleaved `[s0c0 s0c1 … | s1c0 …]` — matches the LSL
  multiplexed chunk layout so the producer does exactly **one memcpy per chunk**.
- Monotonic `uint64_t head` (acquire/release). Readers snapshot `head`, read
  most-recent `window` samples. No tail needed for a live viewer.
- Sizing: `init(channels, min_history_samples)` computes
  `unit = lcm(mapping_granularity, channels * sizeof(float))` and rounds up.
  **This is load-bearing**: 304 ch × 4 B = 1216 bytes does not divide a 4 KB
  page (or 16 KB on Apple Silicon, or 64 KB on Windows), so the physical mirror
  seam and the sample-wrap must be aligned via lcm or the ring silently corrupts
  at every wraparound.

Platform notes:
- **Linux**: `memfd_create` + two `MAP_FIXED` maps over a `PROT_NONE` reservation.
- **macOS**: `shm_open` with a unique pid-scoped name, immediately `shm_unlink`
  (effectively anonymous), same double-map. Apple Silicon page = 16 KB —
  handled by `sysconf(_SC_PAGESIZE)`.
- **Windows**: `CreateFileMapping` + `VirtualAlloc2` placeholder +
  two `MapViewOfFile3` with `MEM_REPLACE_PLACEHOLDER`.
  Requires `_WIN32_WINNT >= 0x0A00` (Win 10 1803+) and **`onecore.lib`**.
  Allocation granularity = 64 KB. MinGW may lack the `VirtualAlloc2` import
  lib — prefer MSVC or clang-cl on Windows.

### Decimation — `minmax_summary.hpp`

Window-relative bucketing shimmers on scroll: the bucket grid is anchored to
the moving window start, so a feature's extreme sample crosses bucket boundaries
each frame, causing per-pixel height flicker. It also rescans ~80k × 304 samples
per frame with 1216-byte strides (cache-hostile).

`MinMaxSummary` uses a **fixed grid keyed to absolute sample index**: bin `k`
always covers absolute samples `[k·B, (k+1)·B)`. A closed bin's `(min, max)` and
its time are immutable. A scrolling view therefore **translates** the bins — no
re-derivation, no shimmer — and per-frame reader work drops to `visible_bins × C`.

- `append(float* chunk, size_t n)` — called by producer immediately after
  `ring.write()` on the same buffer (cache-hot). Folds per sample; commits a bin
  atomically every `B` samples.
- `read(int ch, size_t bins, double dt, double t0, float* x, float* mn, float* mx)`
  — returns the most-recent `bins` closed bins for one channel, ready for
  `ImPlot::PlotShaded`.
- Live edge lags by ≤ `B` samples (e.g. 32/8000 Hz = 4 ms). Negligible.
- Choose `B` so that at maximum zoom-out ~1 bin/pixel
  (e.g. 10 s window, 8 kHz, 1500 px wide → B ≈ 32–64).
- For a wide zoom range keep a small pyramid of levels (B, 4B, 16B …) and pick
  the level nearest 1 bin/pixel. Currently only one level is implemented.

### LSL ingestion

Use `pull_chunk_multiplexed` with a **preallocated** flat buffer:

```cpp
// return value is channel-VALUES written; samples = got / channels
std::size_t got = inlet.pull_chunk_multiplexed(
    buf.data(), ts.data(), buf.size(), ts.size(), 0.5 /*timeout*/);
std::size_t n = got / C;
ring.write(buf.data(), n);
summary.append(buf.data(), n);
```

Set inlet `max_chunklen` and sender chunking to 5–30 ms. For a regular stream,
**do not store per-sample timestamps** — derive x from absolute sample index +
srate using one `(sample_index ↔ LSL_timestamp)` anchor, set once at the first
chunk. Store timestamps only for marker / irregular-rate streams.

`time_correction()` maps the sender's LSL clock to the local clock; call it once
on connect and refresh every ~5 s for cross-stream alignment.

The anchor is never moved: that would shift the whole history, make the plot
jump, and misalign ERP epochs already averaged. A device off its nominal rate
(10 to 100 ppm is typical) and a drifting clock offset are instead taken up by
the **drift map** (`src/drift_map.hpp`). The index gives the "old-frame" time
`x = t0 + i * dt`, and the display time is

```
display(x) = x + G(x) + D(x)
```

- `G` is the step function of recorded dropouts.
- `D` is a continuous piecewise-linear correction with a knot every 5 s of data.
  A small clock servo estimates it from one residual per pull, from the newest
  sample: `(stamp + time_correction) - (x + G(x))`. The servo uses an
  exponentially weighted line fit and a steering term.
- Knots are added only at the newest sample, with their value set by
  continuity. Thus the display time of a published sample never changes.

Gaps, replay breaks and the spectrogram's gap lookup stay keyed in old-frame
time. A dropout is detected on the raw stamps (a jump of more than 0.25 s).
When the fit can steer, its length is set so that the first sample after it
lands on the fitted line; before that, and at a replay break, the length is
the raw stamp difference. `LSL_DRIFT_CORR=0` keeps `D` at 0, for A/B checks.

### SDL_GPU render loop (critical note)

`ImGui_ImplSDLGPU3_PrepareDrawData()` is **mandatory before** `SDL_BeginGPURenderPass`.
SDL_GPU forbids copy ops (vertex/index buffer upload) inside a render pass.
The ordering in `main.cpp` is correct:

```
SDL_AcquireGPUCommandBuffer
SDL_WaitAndAcquireGPUSwapchainTexture
ImGui_ImplSDLGPU3_PrepareDrawData(draw_data, cmd)   ← BEFORE BeginGPURenderPass
SDL_BeginGPURenderPass
ImGui_ImplSDLGPU3_RenderDrawData(draw_data, cmd, pass)
SDL_EndGPURenderPass
SDL_SubmitGPUCommandBuffer
```

---

## Original feature plan (implemented)

The items below were the original build-out plan. All have shipped; they are retained as a
record of intent and to point at where each lives in the code. Verify against the source
before treating any detail as current.

- **`HfStreamSource`** (`src/hf_stream_source.hpp`) — the `InterleavedRing` + `MinMaxSummary`
  producer pulling via `pull_chunk_multiplexed`; the time-axis anchor and `time_correction()`
  refresh live here, and channel labels come from `stream_info.desc()`.
- **Display paths** (`src/main.cpp`) — `MinMaxSummary::read()` + `PlotShaded` envelope with a
  raw `PlotLine` zoomed-in path, plus the marker overlay, heatmap/raster view, lane scales per
  channel type and unit (`src/lane_scale.hpp`) with per-channel gains, spectrum, spectrogram,
  and ERP views.
- **Marker / irregular streams** — detected via `cf_string` / `nominal_srate() == 0`, with a
  separate marker path (`MarkerSource`) and a sample-and-hold path for irregular numeric streams.
- **FFT / spectrogram** — KissFFT (`src/fft.hpp`), rate-limited recompute, STFT spectrogram.
- **Build / platform** — every FetchContent dependency pinned to a tag or commit (SDL3
  `release-3.4.x`, liblsl tagged, imgui docking tag + matching implot tag and test engine commit)
  and a ubuntu / macos / windows CI matrix.

Not yet built: the multi-level min/max pyramid (only one `B` level exists; a scrolling view
still translates bins without re-scanning, so this is a zoom-range refinement, not a gap).

---

## Key invariants to preserve

1. The LSL producer thread is the **only writer** to `InterleavedRing` and
   `MinMaxSummary`. Never write from the render thread.
2. `InterleavedRing::init()` must use the lcm-rounded size — do not bypass it.
3. `PrepareDrawData` must stay before `BeginGPURenderPass`.
4. The `MinMaxSummary` bin grid is anchored to absolute sample index zero of each
   stream — do not reset `binAbs_` or `closed_` after construction.
5. For regular-rate streams, x is computed from sample index, not stored
   per sample — do not add a timestamp array to `InterleavedRing`. The drift
   map turns that x into display time, and it only appends knots at the newest
   sample: never re-map samples that are already published.
