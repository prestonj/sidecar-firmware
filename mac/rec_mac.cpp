// mac/rec_mac.cpp - see rec_mac.h
#include "rec_mac.h"

#include <pthread.h>
#include <unistd.h>
#include <string.h>
#include <atomic>

#include "bridge.h"
#include "bundle_pi.h"
#include "circle/logger.h"
#include "lib_pi.h"
#include "rec_pi.h"   // pi/engine (its <circle/string.h> from mac/shim)
#include "msamp/cardq.h"
#include "samp/autosamp.h"
#include "samp/sampler.h"

extern std::string shim_card_dir;                         // mac/shim/ff_posix.cpp
extern void (*shim_log_sink)(const char* line, int n);    // mac/shim/shim_mac.cpp

namespace mac {
namespace {
pthread_t g_thread;
std::atomic<bool> g_run{false};
std::vector<std::string> g_cmds;
std::atomic<int> g_ui_state{-1};
std::atomic<unsigned> g_ui_secs{0};
// Set by the card thread itself as it starts: pthread_create may store g_thread only after the new thread has run (and
// logged), so comparing with g_thread could send its first lines to the engine thread's log ring.
thread_local bool t_card_thread = false;
std::atomic<bool> g_end_take{false};   // rec_end_take's request, taken by the card thread


void* run(void*) {
  pthread_setname_np("sidecar-card");
  t_card_thread = true;
  for (const std::string& c : g_cmds) rec_pi::Command(c.c_str());
  while (g_run.load(std::memory_order_relaxed)) {   // kernel.cpp's core-0 loop, its card steps in its order
    if (g_end_take.exchange(false)) g_Rec.stop();   // the power-off's (kernel.cpp StopAndPowerOff): on the recorder's thread
    int k = bridge::card_service(8);   // the streams' card requests first
    rec_pi::Poll();            // the recorder's ring to the card: one 64 KB piece at most a call (recorder.h)
    {
      unsigned secs;
      int st = rec_pi::UiState(&secs);   // (the SYSTEM page's: core 0's on the Pi, read here for the engine thread)
      g_ui_secs = secs, g_ui_state = st;
    }
    k += bridge::card_service(8);
    unsigned rec_secs;
    if (!bundle_pi::poll(rec_pi::UiState(&rec_secs))) {   // a project bundle's step, only while the card queue is idle
      k += bridge::card_service(8);
      if (lib_pi::poll()) ++k;   // the sample library's step: one piece, never during a bundle job
    }
    k += bridge::card_service(8);
    bool s = bridge::samp_poll();   // SAMPLING / the AUTO-SAMPLER: a take's step
    if (!k && !s) usleep(500);     // idle: the queue is looked at again within half a millisecond
  }
  return nullptr;
}
}  // namespace

// kernel.cpp's BundleCommand: the bundle job's rescans as console lines (core 0's), here the card thread's commands
void bundle_command(const char* c) {
  if (!lib_pi::command(c) && !rec_pi::Command(c)) CLogger::Get()->Write("bundle", LogWarning, "no console here for %s", c);
}

void rec_init(const std::string& card, void (*log_sink)(const char* line, int n)) {
  shim_card_dir = card;
  shim_log_sink = log_sink;
  rec_pi::Init();            // kernel.cpp's boot order: the recorder,
  bundle_pi::init(bundle_command);   // project bundles' job,
  lib_pi::begin(true);       // the sample library: its index read and the card walked, a piece a pass
}

bool rec_start(const std::vector<std::string>& cmds) {
  g_cmds = cmds;
  g_run = true;
  if (pthread_create(&g_thread, nullptr, run, nullptr) != 0) return g_run = false, false;
  bridge::card_worker(true);   // the card queue's requests now wait for this thread (kernel.cpp: cardq=1, the default)
  return true;
}

void rec_stop() {
  if (!g_run.exchange(false)) return;
  bridge::card_worker(false);   // from now on a request runs on its caller's thread again
  pthread_join(g_thread, nullptr);
  while (bridge::card_service(64)) {        // any still queued: done before the program ends
  }
}

void rec_end_take() { g_end_take = true; }

int rec_ui_state(unsigned* secs) {
  *secs = g_ui_secs;
  return g_ui_state;
}

bool on_rec_thread() { return t_card_thread; }

bool is_rec_command(const std::string& c) {
  for (const char* k : {"rec", "play"}) {
    size_t n = strlen(k);
    if (c.compare(0, n, k) == 0 && (c.size() == n || c[n] == '=')) return true;
  }
  return false;
}
}  // namespace mac
