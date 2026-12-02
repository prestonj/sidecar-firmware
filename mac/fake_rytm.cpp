// mac/fake_rytm.cpp - see fake_rytm.h.
#include "fake_rytm.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include <atomic>
#include <vector>

#include "engine_mac.h"
#include "rt.h"

namespace mac {
namespace {

constexpr int kFrames = 7, kCh = 12, kRate = 48000;

pthread_t g_thread;
std::atomic<bool> g_run{false};
FakeStats g_st;
std::string g_wav;
std::vector<int32_t> g_samples;   // reserved before the thread starts: no allocation on it
double g_burst_at = -1;
int g_burst_ch = 2;

void write_wav() {
  if (g_wav.empty()) return;
  FILE* f = fopen(g_wav.c_str(), "wb");
  if (!f) {
    fprintf(stderr, "sidecar-mac: could not write %s\n", g_wav.c_str());
    return;
  }
  uint32_t bytes = (uint32_t)(g_samples.size() * 4);
  auto u32 = [&](uint32_t x) { fwrite(&x, 4, 1, f); };
  auto u16 = [&](uint16_t x) { fwrite(&x, 2, 1, f); };
  fwrite("RIFF", 1, 4, f), u32(36 + bytes), fwrite("WAVEfmt ", 1, 8, f), u32(16), u16(1), u16(kCh), u32(kRate);
  u32(kRate * 4 * kCh), u16(4 * kCh), u16(32), fwrite("data", 1, 4, f), u32(bytes);
  fwrite(g_samples.data(), 4, g_samples.size(), f);
  fclose(f);
  printf("sidecar-mac: wrote %s (%zu frames, %d channels: the host -> Rytm order, voices on 4..11)\n", g_wav.c_str(),
         g_samples.size() / kCh, kCh);
}

void* fake_thread(void*) {
  pthread_setname_np("sidecar fake rytm");
  request_rt_block(g_st.rt, sizeof g_st.rt);
  transport_stream_start();   // a new stream (engine_mac.h)
  engine_set_streaming(true);
  const double block_us = 1e6 * kFrames / kRate;
  uint64_t t0 = mach_absolute_time(), n = 0;
  int32_t fr[kFrames][kCh], in[kFrames][kCh];
  // --in-burst: 50 ms of 1 kHz at -12 dBFS on one IN channel (a voice stem: a drum hit for the send FX's input)
  const uint64_t burst_from = g_burst_at >= 0 ? (uint64_t)(g_burst_at * kRate) : ~0ull, burst_to = burst_from + kRate / 20;
  while (g_run) {
    uint64_t due = t0 + us_to_ticks(block_us * (double)n);
    mach_wait_until(due);
    int64_t late = (int64_t)((mach_absolute_time() - due) * 1000 / ticks_per_us_x1000());
    if (late > block_us) ++g_st.late;
    if (late > (int64_t)g_st.max_late_us) g_st.max_late_us = (uint32_t)late;
    memset(in, 0, sizeof in);   // the fake Rytm sends no audio of its own
    for (int f = 0; f < kFrames; ++f) {
      uint64_t i = n * kFrames + (uint64_t)f;
      if (i >= burst_from && i < burst_to) in[f][g_burst_ch] = (int32_t)(0.25 * sin(2 * M_PI * 1000.0 * (double)i / kRate) * 2147483647.0);
    }
    transport_in(in, kFrames);   // as the USB link: IN first, then the OUT block it paces
    transport_out(fr, kFrames);
    for (int f = 0; f < kFrames; ++f)
      for (int c = 0; c < kCh; ++c) {
        float a = fabsf((float)fr[f][c] / 2147483648.0f);
        if (a > g_st.out_peak[c]) g_st.out_peak[c] = a;
      }
    if (g_samples.size() + kFrames * kCh <= g_samples.capacity())
      g_samples.insert(g_samples.end(), &fr[0][0], &fr[0][0] + kFrames * kCh);
    ++g_st.blocks, ++n;
  }
  engine_set_streaming(false);
  return nullptr;
}

}  // namespace

bool fake_start(const std::string& wav, double seconds, double burst_at, int burst_ch) {
  g_wav = wav;
  g_burst_at = burst_at, g_burst_ch = burst_ch < 0 || burst_ch >= kCh ? 2 : burst_ch;
  g_st = {};
  if (!wav.empty()) g_samples.reserve((size_t)((seconds + 1) * kRate) * kCh);
  g_run = true;
  return pthread_create(&g_thread, nullptr, fake_thread, nullptr) == 0;
}

void fake_stop() {
  if (!g_run) return;
  g_run = false;
  pthread_join(g_thread, nullptr);
  write_wav();
}

FakeStats fake_stats_take() {
  FakeStats s = g_st;
  memset(g_st.out_peak, 0, sizeof g_st.out_peak);
  g_st.max_late_us = 0;
  return s;
}

}  // namespace mac
