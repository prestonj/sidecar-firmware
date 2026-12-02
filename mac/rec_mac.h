// mac/rec_mac.h - the recorder and the takes' playback (pi/engine/recorder.cpp, rec_play.cpp, rec_pi.cpp, compiled
// unchanged; Circle and FatFs from mac/shim). The Pi runs rec_pi's card side in core 0's loop; core 0's other job, the
// USB stream, is the Mac's real-time USB thread, which must never wait on a file, so the card side gets its own
// thread here (normal priority): the console's rec= / play= commands (core 0's on the Pi), then core 0's loop's card
// steps in its order, as far as the Mac has them: the card queue's service (cardq::set_worker on, as the Pi's cardq=1
// default), rec_pi::Poll, a project bundle's step (bundle_pi), the sample library's (lib_pi), the sampler's
// (bridge::samp_poll). Not here: the looper's KEEP (the looper is off in 0.5.2).
#pragma once
#include <string>
#include <vector>

namespace mac {
// before the engine thread starts, after the card folder is set: rec_pi::Init (the ring's memory, the boot scan)
void rec_init(const std::string& card, void (*log_sink)(const char* line, int n));
// the card thread: the rec= / play= commands first (--cmd, in order), then rec_pi::Poll about every millisecond
bool rec_start(const std::vector<std::string>& cmds);
void rec_stop();
void rec_end_take();   // any thread: a take in progress ends (g_Rec.stop on the card thread, as core 0 does at a power-off)
bool on_rec_thread();   // the caller is the card thread (its log lines go to their own ring)
int rec_ui_state(unsigned* secs);   // rec_pi::UiState as the card thread last read it (0 idle, 1 armed, 2 recording), -1 none
bool is_rec_command(const std::string& c);   // "rec", "rec=...", "play", "play=..."
}  // namespace mac
