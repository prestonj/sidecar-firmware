// mac/ob_probe.c - phase 0b and 0c of docs/macos-port.md: can macOS keep the Rytm's Overbridge stream? (libusb)
//
// The Mac as the Rytm MKII's Overbridge host over libusb, nothing else: it claims interfaces 1 (IN) and 2 (OUT) at
// alt 3, keeps interrupt IN transfers in flight on 0x83, answers each IN block with one OUT block on 0x03 (silence,
// or a quiet test tone with --tone), and counts. A stock Rytm in OVERBRIDGE mode is enough: no mod, no flash.
// Wire format: teensy/libraries/RytmHost/ob_block.h. The Linux prototype this follows: pi/linux/engine/engine.c.
// The counting, the report and the options are ob_common.h's, shared with ob_probe_iokit.c.
//
// On macOS, libusb receives IOKit's completions on an internal run-loop thread of its own and hands them to the
// caller's event thread: --no-rt or not, that internal thread runs at normal priority (see ob_probe_iokit.c).
//
//   ob_probe [--seconds N] [--xfers N] [--blocks N] [--tone] [--midi] [--no-rt]
//
// Quit Elektron's Overbridge Engine first: it holds the same interfaces.
// Exit status: 0 PASS, 1 FAIL or MARGINAL, 2 could not start.
#include <libusb.h>

#include "ob_common.h"

static libusb_context *g_ctx;
static libusb_device_handle *g_dev;
static struct libusb_transfer *g_in[MAX_XFERS], *g_out[MAX_XFERS];
static uint8_t g_inbuf[MAX_XFERS][MAX_BLOCKS * BLOCK], g_outbuf[MAX_XFERS][MAX_BLOCKS * BLOCK];
static int g_out_busy[MAX_XFERS];   // event thread only
static int g_in_live;               // IN transfers still owned by libusb (for the clean stop)

static void LIBUSB_CALL out_cb(struct libusb_transfer *t) {
  if (t->status == LIBUSB_TRANSFER_COMPLETED) atomic_fetch_add(&st.out_blocks, (unsigned)(t->actual_length / BLOCK));
  else if (t->status != LIBUSB_TRANSFER_CANCELLED) atomic_fetch_add(&st.out_err, 1);
  g_out_busy[(intptr_t)t->user_data] = 0;
}

static void send_out(int nblocks) {   // the Rytm is the clock: as many OUT blocks as IN blocks arrived
  int i = 0;
  while (i < cfg.xfers && g_out_busy[i]) i++;
  if (i == cfg.xfers) {
    atomic_fetch_add(&st.out_starved, 1);
    return;
  }
  for (int k = 0; k < nblocks; k++) fill_out_block(g_outbuf[i] + k * BLOCK);
  g_out[i]->length = nblocks * BLOCK;
  g_out_busy[i] = 1;
  if (libusb_submit_transfer(g_out[i])) g_out_busy[i] = 0, atomic_fetch_add(&st.out_err, 1);
}

static void LIBUSB_CALL in_cb(struct libusb_transfer *t) {
  if (t->status == LIBUSB_TRANSFER_CANCELLED || g_stop) {
    g_in_live--;
    return;
  }
  if (t->status == LIBUSB_TRANSFER_COMPLETED) {
    int n = in_data(t->buffer, t->actual_length);
    if (n) send_out(n);
  } else {
    atomic_fetch_add(&st.in_err, 1);
  }
  if (libusb_submit_transfer(t)) atomic_fetch_add(&st.in_err, 1), g_in_live--;
}

static const char *ep_type(uint8_t attr) {
  static const char *n[] = {"control", "isochronous", "bulk", "interrupt"};
  return n[attr & 3];
}

static void print_descriptor(libusb_device *d) {
  struct libusb_config_descriptor *cd;
  if (libusb_get_config_descriptor(d, 0, &cd)) {
    printf("[usb] could not read the configuration descriptor\n");
    return;
  }
  printf("[usb] configuration %u, %u interfaces\n", cd->bConfigurationValue, cd->bNumInterfaces);
  for (int i = 0; i < cd->bNumInterfaces; i++)
    for (int a = 0; a < cd->interface[i].num_altsetting; a++) {
      const struct libusb_interface_descriptor *id = &cd->interface[i].altsetting[a];
      printf("  if %u alt %u class %02x/%02x:", id->bInterfaceNumber, id->bAlternateSetting, id->bInterfaceClass,
             id->bInterfaceSubClass);
      for (int e = 0; e < id->bNumEndpoints; e++) {
        const struct libusb_endpoint_descriptor *ed = &id->endpoint[e];
        printf(" ep %02x %s %u B/%u", ed->bEndpointAddress, ep_type(ed->bmAttributes), ed->wMaxPacketSize & 0x7FF,
               ed->bInterval);
      }
      printf("\n");
    }
  libusb_free_config_descriptor(cd);
}

static int usb_setup(void) {
  int r;
  if ((r = libusb_init(&g_ctx))) {
    printf("[usb] libusb_init: %s\n", libusb_error_name(r));
    return -1;
  }
  g_dev = libusb_open_device_with_vid_pid(g_ctx, VID, PID);
  if (!g_dev) {
    printf("[usb] no Analog Rytm MKII in OVERBRIDGE mode (%04x:%04x) found.\n"
           "      Check: the USB cable, SETTINGS > SYSTEM > USB CONFIG on the Rytm is OVERBRIDGE.\n",
           VID, PID);
    return -1;
  }
  libusb_device *d = libusb_get_device(g_dev);
  static const char *speed[] = {"unknown", "low", "full", "high", "super", "super+"};
  int sp = libusb_get_device_speed(d);
  printf("[usb] found %04x:%04x on bus %u port %u, %s speed\n", VID, PID, libusb_get_bus_number(d),
         libusb_get_port_number(d), sp >= 0 && sp <= 5 ? speed[sp] : "?");
  if (sp != LIBUSB_SPEED_HIGH)
    printf("[usb] WARNING: not high speed. Overbridge needs a high-speed link: avoid hubs and USB 1.1 adapters.\n");
  print_descriptor(d);
  // No set_configuration and no kernel-driver detach: CoreMIDI holds interface 5 and must keep it.
  if ((r = libusb_claim_interface(g_dev, IFACE_IN)) || (r = libusb_claim_interface(g_dev, IFACE_OUT))) {
    printf("[usb] claiming interfaces %d/%d failed: %s.\n"
           "      Most likely Elektron's Overbridge Engine (or another app) has them: quit it and run again.\n",
           IFACE_IN, IFACE_OUT, libusb_error_name(r));
    return -1;
  }
  if ((r = libusb_set_interface_alt_setting(g_dev, IFACE_IN, ALT)) ||
      (r = libusb_set_interface_alt_setting(g_dev, IFACE_OUT, ALT))) {
    printf("[usb] alt setting %d failed: %s\n", ALT, libusb_error_name(r));
    return -1;
  }
  libusb_clear_halt(g_dev, IN_EP);
  libusb_clear_halt(g_dev, OUT_EP);
  for (int i = 0; i < cfg.xfers; i++) {
    g_in[i] = libusb_alloc_transfer(0);
    libusb_fill_interrupt_transfer(g_in[i], g_dev, IN_EP, g_inbuf[i], cfg.blocks * BLOCK, in_cb, NULL, 0);
    g_out[i] = libusb_alloc_transfer(0);
    libusb_fill_interrupt_transfer(g_out[i], g_dev, OUT_EP, g_outbuf[i], BLOCK, out_cb, (void *)(intptr_t)i, 1000);
  }
  for (int i = 0; i < cfg.xfers; i++) {
    if ((r = libusb_submit_transfer(g_in[i]))) {
      printf("[usb] IN submit failed: %s\n", libusb_error_name(r));
      return -1;
    }
    g_in_live++;
  }
  printf("[usb] streaming: %d IN transfers of %d block(s) (%d B) in flight, OUT %s\n", cfg.xfers, cfg.blocks,
         cfg.blocks * BLOCK, cfg.tone ? "a 440 Hz tone at -24 dBFS on MAIN L/R" : "silence");
  return 0;
}

static void *usb_thread(void *arg) {
  (void)arg;
  request_rt();
  printf("[rt] event thread real-time policy: %s\n", g_rt_msg);
  while (!g_stop) {
    struct timeval tv = {0, 100000};
    libusb_handle_events_timeout_completed(g_ctx, &tv, NULL);
  }
  for (int i = 0; i < cfg.xfers; i++) libusb_cancel_transfer(g_in[i]);
  for (int k = 0; k < 50 && g_in_live > 0; k++) {   // let the cancellations come back before the handle closes
    struct timeval tv = {0, 20000};
    libusb_handle_events_timeout_completed(g_ctx, &tv, NULL);
  }
  return NULL;
}

static void usb_teardown(void) {
  libusb_release_interface(g_dev, IFACE_IN);
  libusb_release_interface(g_dev, IFACE_OUT);
  libusb_close(g_dev);
  libusb_exit(g_ctx);
}

int main(int argc, char **argv) {
  static const struct Transport tr = {"libusb", usb_setup, usb_thread, usb_teardown};
  return probe_main(argc, argv, &tr);
}
