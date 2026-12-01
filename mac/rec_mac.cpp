// mac/rec_mac.cpp - see rec_mac.h
#include "rec_mac.h"

#include <pthread.h>
#include <unistd.h>
#include <string.h>
#include <atomic>

#include "rec_pi.h"   // pi/engine (its <circle/string.h> from mac/shim)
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

void* run(void*) {
  pthread_setname_np("sidecar-card");
  for (const std::string& c : g_cmds) rec_pi::Command(c.c_str());
  while (g_run.load(std::memory_order_relaxed)) {
    rec_pi::Poll();   // one 64 KB piece at most a call (recorder.h)
    {
      unsigned secs;
      int st = rec_pi::UiState(&secs);   // (the SYSTEM page's: core 0's on the Pi, read here for the engine thread)
      g_ui_secs = secs, g_ui_state = st;
    }
    core::samp::poll();   // SAMPLING / the AUTO-SAMPLER: a take's step (bridge::samp_poll)
    core::samp::asamp_poll();
    usleep(1000);
  }
  return nullptr;
}
}  // namespace

void rec_init(const std::string& card, void (*log_sink)(const char* line, int n)) {
  shim_card_dir = card;
  shim_log_sink = log_sink;
  rec_pi::Init();
}

bool rec_start(const std::vector<std::string>& cmds) {
  g_cmds = cmds;
  g_run = true;
  if (pthread_create(&g_thread, nullptr, run, nullptr) != 0) return g_run = false, false;
  return true;
}

void rec_stop() {
  if (!g_run.exchange(false)) return;
  pthread_join(g_thread, nullptr);
}

int rec_ui_state(unsigned* secs) {
  *secs = g_ui_secs;
  return g_ui_state;
}

bool on_rec_thread() { return g_run.load(std::memory_order_relaxed) && pthread_equal(pthread_self(), g_thread); }

bool is_rec_command(const std::string& c) {
  for (const char* k : {"rec", "play"}) {
    size_t n = strlen(k);
    if (c.compare(0, n, k) == 0 && (c.size() == n || c[n] == '=')) return true;
  }
  return false;
}
}  // namespace mac
