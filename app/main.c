// SPDX-License-Identifier: MIT
#include "bench.h"
#include "mesh/packet.h"
#include "traffic.h"
#include <furi.h>
#include <gui/gui.h>
#include <input/input.h>
#include <stdio.h>
#include <string.h>
#include <subghz/devices/cc1101_int/cc1101_int_interconnect.h>
#include <subghz/devices/devices.h>

// LoRa62 async FSK preset, Paul Timmins, Flipper-LoRa-Detect-RX
// 0e6fc52cf140e749b7b9903cbc72db6c370af24d, app/profiles.h (MIT).
static uint8_t preset[] = {
    0x02, 0x0D, 0x0B, 0x06, 0x08, 0x32, 0x07, 0x04, 0x14, 0x00, 0x13, 0x02,
    0x12, 0x04, 0x11, 0xF8, 0x10, 0xAB, 0x15, 0x42, 0x18, 0x18, 0x19, 0x14,
    0x1D, 0x91, 0x1C, 0x00, 0x1B, 0x07, 0x20, 0xFB, 0x22, 0x10, 0x21, 0x56,
    0,    0,    0xC0, 0,    0,    0,    0,    0,    0,    0};

static const int16_t fixture[] = {
#include "fixture.inc"
};

typedef struct {
  FuriStreamBuffer *pulses;
  FuriMessageQueue *keys;
  FuriMutex *lock;
  Traffic *traffic;
  volatile bool overflow;
  bool menu_open;
  unsigned menu_selection;
  char lines[5][32];
} App;

typedef struct {
  unsigned syncs, packets, bad, losses, dropped;
  int sync_rssi;
} Stats;

typedef struct {
  unsigned age, page;
  bool open;
  TrafficEntry entry;
} History;

static void pulse(bool high, uint32_t us, void *context) {
  App *app = context;
  uint32_t word = us | (high ? 0x80000000u : 0);
  if (!app->overflow &&
      (us >= 0x80000000u ||
       furi_stream_buffer_send(app->pulses, &word, sizeof(word), 0) !=
           sizeof(word)))
    app->overflow = true;
}

static void input(InputEvent *event, void *context) {
  App *app = context;
  if (event->type == InputTypeShort || event->type == InputTypeLong) {
    furi_message_queue_put(app->keys, event, 0);
  }
}

static void draw(Canvas *canvas, void *context) {
  App *app = context;
  canvas_clear(canvas);
  canvas_set_font(canvas, FontSecondary);
  furi_mutex_acquire(app->lock, FuriWaitForever);
  if (app->menu_open) {
    static const char *const items[] = {"Packet history", "Change band",
                                        "TX on / off", "Diagnostics", "Close"};
    canvas_draw_box(canvas, 0, 0, 128, 13);
    canvas_set_color(canvas, ColorWhite);
    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str(canvas, 6, 10, "MeshCore");
    canvas_set_font(canvas, FontSecondary);
    canvas_draw_str(canvas, 82, 10, "MENU");
    canvas_set_color(canvas, ColorBlack);
    unsigned first = app->menu_selection > 2 ? app->menu_selection - 2 : 0;
    for (unsigned row = 0; row < 3; ++row) {
      unsigned index = first + row;
      unsigned y = 15 + row * 12;
      if (index == app->menu_selection) {
        canvas_draw_rbox(canvas, 2, y, 124, 11, 2);
        canvas_set_color(canvas, ColorWhite);
      }
      if (index == 0) {
        canvas_draw_frame(canvas, 7, y + 2, 7, 7);
        canvas_draw_line(canvas, 9, y + 4, 12, y + 4);
        canvas_draw_line(canvas, 9, y + 6, 12, y + 6);
      } else if (index == 1) {
        canvas_draw_line(canvas, 10, y + 2, 10, y + 8);
        canvas_draw_line(canvas, 7, y + 3, 13, y + 3);
        canvas_draw_dot(canvas, 8, y + 5);
        canvas_draw_dot(canvas, 12, y + 5);
      } else if (index == 2) {
        canvas_draw_frame(canvas, 7, y + 3, 8, 5);
        canvas_draw_line(canvas, 15, y + 4, 15, y + 6);
      } else if (index == 3) {
        canvas_draw_circle(canvas, 11, y + 5, 4);
        canvas_draw_line(canvas, 11, y + 5, 13, y + 3);
      } else {
        canvas_draw_line(canvas, 8, y + 3, 13, y + 8);
        canvas_draw_line(canvas, 13, y + 3, 8, y + 8);
      }
      canvas_draw_str(canvas, 20, y + 9, items[index]);
      canvas_set_color(canvas, ColorBlack);
    }
    canvas_draw_line(canvas, 0, 52, 127, 52);
    canvas_draw_rframe(canvas, 2, 54, 30, 10, 2);
    canvas_draw_str(canvas, 7, 62, "Up");
    canvas_draw_rframe(canvas, 34, 54, 37, 10, 2);
    canvas_draw_str(canvas, 38, 62, "Down");
    canvas_draw_rframe(canvas, 73, 54, 25, 10, 2);
    canvas_draw_str(canvas, 78, 62, "OK");
    canvas_draw_rframe(canvas, 100, 54, 27, 10, 2);
    canvas_draw_str(canvas, 103, 62, "Back");
  } else {
    canvas_draw_box(canvas, 0, 0, 128, 12);
    canvas_set_color(canvas, ColorWhite);
    canvas_draw_str(canvas, 3, 9, app->lines[0]);
    canvas_set_color(canvas, ColorBlack);
    for (unsigned i = 1; i < COUNT_OF(app->lines); ++i) {
      if (i == 4 && !strcmp(app->lines[i], "OK: enable  Back: off")) {
        canvas_draw_rframe(canvas, 2, 53, 59, 11, 2);
        canvas_draw_str(canvas, 6, 62, "OK: enable");
        canvas_draw_rframe(canvas, 65, 53, 61, 11, 2);
        canvas_draw_str(canvas, 69, 62, "Back: off");
      } else {
        canvas_draw_str(canvas, 3, 10 + 13 * i, app->lines[i]);
      }
    }
  }
  furi_mutex_release(app->lock);
}

static void listen(const SubGhzDevice *radio, App *app, RxStream *rx, RxSf sf) {
  // Called only with the ISR stopped. Never bridge a gap or a retune.
  rx_reset(rx, sf);
  furi_stream_buffer_reset(app->pulses);
  app->overflow = false;
  subghz_devices_idle(radio);
  subghz_devices_load_preset(radio, FuriHalSubGhzPresetCustom, preset);
  subghz_devices_set_frequency(radio, sf == RxSf8 ? 869618000 : 910525000);
  subghz_devices_flush_rx(radio);
  subghz_devices_start_async_rx(radio, pulse, app);
}

static void benchmark(App *app, RxStream *rx) {
  enum { Frames = 512 };
  unsigned good = 0;
  rx_reset(rx, RxSf8);
  uint32_t start = furi_get_tick();
  for (unsigned frame = 0; frame < Frames; ++frame) {
    for (unsigned j = 0; j < COUNT_OF(fixture); ++j) {
      int v = fixture[j];
      if (rx_feed(rx, v > 0, v > 0 ? v : -v) != RxPacket)
        continue;
      if (rx->length != 37 || rx->coding_rate != 8 || rx->data[0] != 0x15 ||
          rx->data[1] != 0x40 || rx->data[2] != 0x11)
        continue;
      unsigned i = 0;
      while (i < 34 && rx->data[3 + i] == i)
        ++i;
      if (i == 34)
        ++good;
    }
  }
  uint32_t ticks = furi_get_tick() - start;
  unsigned us =
      (uint64_t)ticks * 1000000u / (Frames * furi_kernel_get_tick_frequency());
  furi_mutex_acquire(app->lock, FuriWaitForever);
  snprintf(app->lines[0], 32, "SF8 synthetic / RX paused");
  snprintf(app->lines[1], 32, "37 B CR4/8: %u/%u OK", good, Frames);
  snprintf(app->lines[2], 32, "Mean: %u us/frame", us);
  snprintf(app->lines[3], 32, "%s", traffic_check(app->traffic));
  snprintf(app->lines[4], 32, "OK: resume    Back: exit");
  furi_mutex_release(app->lock);
}

// Freeze the selected record while reading its pages. New packets still log.
static void browse(App *app, History *h, InputKey key) {
  if (key == InputKeyBack) {
    h->open = false;
    return;
  }
  if (key == InputKeyLeft && h->page)
    --h->page;
  if (key == InputKeyRight && strlen(h->entry.text) > 36 * (h->page + 1))
    ++h->page;
  if (key != InputKeyUp && key != InputKeyDown)
    return;
  unsigned age = h->open ? h->age : 0;
  if (h->open && key == InputKeyUp)
    ++age;
  if (h->open && key == InputKeyDown && age)
    --age;
  bool error;
  if (traffic_read(app->traffic, age, &h->entry, &error) > age) {
    h->open = true;
    h->age = age;
    h->page = 0;
  }
}

static void update(App *app, const Stats *stats, const History *h, RxSf sf,
                   int rssi, const char *notice) {
  TrafficEntry newest;
  Companion *usb = traffic_companion(app->traffic);
  bool error;
  unsigned count = traffic_read(app->traffic, 0, &newest, &error);
  if (count && newest.sf != sf)
    count = 0;
  furi_mutex_acquire(app->lock, FuriWaitForever);
  char (*line)[32] = app->lines;
  if (h->open) {
    const TrafficEntry *e = &h->entry;
    const char *text = e->text + h->page * 36;
    snprintf(line[0], 32, "#%u %.16s %uB", h->age + 1, e->label, e->length);
    snprintf(line[1], 32, "SF%u %d dBm  %u hops", e->sf, e->rssi, e->hops);
    snprintf(line[2], 32, "%.18s", text);
    snprintf(line[3], 32, "%.18s", strlen(text) > 18 ? text + 18 : "");
    snprintf(line[4], 32, "Up/Dn log  L/R page %u", h->page + 1);
  } else {
    snprintf(line[0], 32, "%s %d %s",
             sf == RxSf8 ? "869.618 SF8" : "910.525 SF7", rssi,
             error ? "ERR" : companion_status(usb));
    snprintf(line[1], 32, "Sync %u OK %u Bad %u", stats->syncs, stats->packets,
             stats->bad);
    if (stats->losses || stats->dropped)
      snprintf(line[2], 32, "Loss RF:%u log:%u", stats->losses, stats->dropped);
    else if (count)
      snprintf(line[2], 32, "%.15s %uB", newest.label, newest.length);
    else
      snprintf(line[2], 32, "MeshCore: listening");
    if (notice)
      snprintf(line[3], 32, "%.25s", notice);
    else if (count && newest.text[0])
      snprintf(line[3], 32, "%.18s%s", newest.text,
               strlen(newest.text) > 18 ? "..." : "");
    else if (count)
      snprintf(line[3], 32, "%d dBm CR4/%u %u hops", newest.rssi, newest.cr,
               newest.hops);
    else
      snprintf(line[3], 32, "OK: menu   Up: history");
    snprintf(line[4], 32, "%s",
             sf != RxSf8                 ? "Up: log   RX only"
             : companion_tx_enabled(usb) ? "TX ON (bench) v: off"
                                         : "TX OFF  v: enable");
  }
  furi_mutex_release(app->lock);
}

// Cooldown follows monotonic ticks, not the clock set by a USB host.
static bool cooling(uint32_t last) {
  return last && furi_get_tick() - last < furi_ms_to_ticks(60000);
}

// RX is stopped. A second, distinct long press is required after preparing
// the waveform. Timeout and Back discard it without keying the radio.
static const char *test_tx(App *app, ViewPort *view, uint32_t *last_tx) {
  uint32_t timestamp = traffic_time(app->traffic);
  if (timestamp < 1704067200U)
    return "Set clock first";
  if (cooling(*last_tx))
    return "TX cooldown: 60 s";
  uint8_t packet[255];
  size_t len = mesh_channel_packet(packet, timestamp, "FZ: Test");
  TxWave *wave = NULL;
  const char *result = bench_prepare(&wave, packet, len);
  if (result)
    return result;
  furi_mutex_acquire(app->lock, FuriWaitForever);
  snprintf(app->lines[0], 32, "Shielded bench only");
  snprintf(app->lines[1], 32, "869.618 SF8  Local");
  snprintf(app->lines[2], 32, "#test: FZ: Test");
  snprintf(app->lines[3], 32, "Hold Right: send once");
  snprintf(app->lines[4], 32, "Back: cancel (20 s)");
  furi_mutex_release(app->lock);
  view_port_update(view);
  result = "TX cancelled";
  uint32_t start = furi_get_tick(), limit = furi_ms_to_ticks(20000);
  for (;;) {
    uint32_t elapsed = furi_get_tick() - start;
    InputEvent input;
    if (elapsed >= limit ||
        furi_message_queue_get(app->keys, &input, limit - elapsed) !=
            FuriStatusOk ||
        input.key == InputKeyBack)
      break;
    if (input.key == InputKeyRight && input.type == InputTypeLong &&
        companion_tx_enabled(traffic_companion(app->traffic))) {
      bool complete;
      *last_tx = furi_get_tick();
      result = bench_send(wave, BenchMinDbm, &complete);
      traffic_tx(app->traffic, NULL, result, complete);
      break;
    }
  }
  free(wave);
  return result;
}

int32_t meshcore_companion_app(void *args) {
  UNUSED(args);
  subghz_devices_init();
  const SubGhzDevice *radio =
      subghz_devices_get_by_name(SUBGHZ_DEVICE_CC1101_INT_NAME);
  if (!radio) {
    subghz_devices_deinit();
    return 1;
  }
  App app = {.pulses = furi_stream_buffer_alloc(4096, 128),
             .keys = furi_message_queue_alloc(8, sizeof(InputEvent)),
             .traffic = traffic_start(),
             .lock = furi_mutex_alloc(FuriMutexTypeNormal)};
  Gui *gui = furi_record_open(RECORD_GUI);
  ViewPort *view = view_port_alloc();
  view_port_draw_callback_set(view, draw, &app);
  view_port_input_callback_set(view, input, &app);
  gui_add_view_port(gui, view, GuiLayerFullscreen);
  RxStream rx;
  RxSf sf = RxSf8;
  Companion *usb = traffic_companion(app.traffic);
  Stats stats = {0};
  bool paused = false, tx_warning = false;
  bool have_pending = false;
  RadioRequest pending = {0};
  History history = {0};
  const char *notice = NULL;
  uint32_t notice_start = 0, last_tx = 0;
  subghz_devices_reset(radio);
  listen(radio, &app, &rx, sf);
  uint32_t next_draw = furi_get_tick();
  for (;;) {
    InputEvent event;
    if (furi_message_queue_get(app.keys, &event,
                               paused ? furi_ms_to_ticks(25) : 0) ==
        FuriStatusOk) {
      InputKey key = event.key;
      bool menu_action = false, menu_consumed = false;
      next_draw = furi_get_tick();
      furi_mutex_acquire(app.lock, FuriWaitForever);
      if (app.menu_open) {
        menu_consumed = true;
        if (event.type == InputTypeShort) {
          if (key == InputKeyUp && app.menu_selection)
            --app.menu_selection;
          else if (key == InputKeyDown && app.menu_selection < 4)
            ++app.menu_selection;
          else if (key == InputKeyBack)
            app.menu_open = false;
          else if (key == InputKeyOk) {
            static const InputKey actions[] = {InputKeyUp, InputKeyRight,
                                               InputKeyDown, InputKeyOk};
            unsigned selection = app.menu_selection;
            app.menu_open = false;
            if (selection < COUNT_OF(actions)) {
              key = actions[selection];
              menu_action = true;
              menu_consumed = false;
            }
          }
          view_port_update(view);
        }
      } else if (!paused && !history.open && !tx_warning &&
                 event.type == InputTypeShort && key == InputKeyOk) {
        app.menu_open = true;
        app.menu_selection = 0;
        menu_consumed = true;
        view_port_update(view);
      }
      furi_mutex_release(app.lock);
      if (menu_action && key == InputKeyDown && sf != RxSf8) {
        notice = "TX unavailable on SF7";
        notice_start = furi_get_tick();
        menu_consumed = true;
      }
      if (menu_consumed) {
        // Keep servicing the radio while the menu is open.
      } else if (tx_warning) {
        if (event.type == InputTypeShort &&
            (key == InputKeyOk || key == InputKeyBack)) {
          tx_warning = false;
          notice = key == InputKeyOk && companion_set_tx(usb, true)
                       ? "TX enabled"
                       : "TX remains off";
          notice_start = furi_get_tick();
        }
      } else if (!paused && !history.open && event.type == InputTypeShort &&
                 key == InputKeyDown && sf == RxSf8) {
        if (companion_tx_enabled(usb)) {
          companion_set_tx(usb, false);
          notice = "TX disabled";
          notice_start = furi_get_tick();
        } else {
          tx_warning = true;
          furi_mutex_acquire(app.lock, FuriWaitForever);
          snprintf(app.lines[0], 32, "Enable stock-radio TX?");
          snprintf(app.lines[1], 32, "TX is EXPERIMENTAL");
          snprintf(app.lines[2], 32, "Shielded bench only");
          snprintf(app.lines[3], 32, "May transmit auto ACKs");
          snprintf(app.lines[4], 32, "OK: enable  Back: off");
          furi_mutex_release(app.lock);
          view_port_update(view);
        }
      } else if (event.type == InputTypeLong) {
        if (!paused && !history.open && key == InputKeyOk && sf == RxSf8 &&
            companion_tx_enabled(usb)) {
          subghz_devices_stop_async_rx(radio);
          subghz_devices_idle(radio);
          notice = test_tx(&app, view, &last_tx);
          notice_start = furi_get_tick();
          listen(radio, &app, &rx, sf);
        }
      } else if (!paused &&
                 (history.open || key == InputKeyUp || key == InputKeyDown)) {
        browse(&app, &history, key);
      } else if (key == InputKeyBack && companion_tx_enabled(usb)) {
        companion_set_tx(usb, false);
        notice = "TX disabled";
        notice_start = furi_get_tick();
      } else if (key == InputKeyBack) {
        break;
      } else if ((key == InputKeyOk && (paused || menu_action)) ||
                 (!paused && (key == InputKeyLeft || key == InputKeyRight))) {
        if (!paused) {
          subghz_devices_stop_async_rx(radio);
          subghz_devices_idle(radio);
        }
        if (key == InputKeyOk) {
          paused = !paused;
          if (paused)
            companion_set_tx(usb, false);
        } else {
          sf = sf == RxSf8 ? RxSf7 : RxSf8;
          companion_select_band(usb, sf);
          stats = (Stats){0};
        }
        if (paused) {
          benchmark(&app, &rx);
          view_port_update(view);
        } else {
          listen(radio, &app, &rx, sf);
          next_draw = furi_get_tick();
        }
      }
    }
    RxSf selected = companion_band(usb);
    if (selected != sf) {
      if (!paused)
        subghz_devices_stop_async_rx(radio);
      sf = selected;
      stats = (Stats){0};
      if (!paused)
        listen(radio, &app, &rx, sf);
      next_draw = furi_get_tick();
    }
    if (paused)
      continue;
    uint32_t words[64];
    size_t bytes = furi_stream_buffer_receive(app.pulses, words, sizeof(words),
                                              furi_ms_to_ticks(1));
    if (app.overflow) {
      ++stats.losses;
      subghz_devices_stop_async_rx(radio);
      listen(radio, &app, &rx, sf);
    } else {
      for (size_t i = 0; i < bytes / sizeof(*words); ++i) {
        RxEvent event = rx_feed(&rx, words[i] >> 31, words[i] & 0x7fffffffu);
        if (event == RxSync) {
          ++stats.syncs;
          stats.sync_rssi = (int)subghz_devices_get_rssi(radio);
        }
        if (event == RxBadCrc || event == RxBadHeader)
          ++stats.bad;
        if (event == RxPacket) {
          ++stats.packets;
          if (!traffic_receive(app.traffic, &rx, stats.sync_rssi))
            ++stats.dropped;
        }
      }
    }
    companion_rx_busy(usb, rx.active);
    // Defer a queued frame until any current receive is complete. The RF
    // stays in RX continuously while the toggle is enabled.
    if (!rx.active) {
      if (!have_pending && companion_take(usb, &pending))
        have_pending = true;
      if (have_pending) {
        RadioRequest request = pending;
        have_pending = false;
        TxWave *wave = NULL;
        bool complete = false;
        notice = "App TX cancelled";
        if (request.size && sf == RxSf8 && companion_tx_enabled(usb)) {
          subghz_devices_stop_async_rx(radio);
          subghz_devices_idle(radio);
          notice = bench_prepare(&wave, request.bytes, request.size);
          if (!notice) {
            notice = "TX disabled";
            if (companion_can_send(usb, &request)) {
              last_tx = furi_get_tick();
              notice = bench_send(wave, request.tx_power, &complete);
            }
            free(wave);
          }
          listen(radio, &app, &rx, sf);
        }
        traffic_tx(app.traffic, &request, notice, complete);
        notice_start = next_draw = furi_get_tick();
      }
    }
    if (bytes)
      furi_delay_tick(1); // Let the low-priority USB/SD worker make progress.
    uint32_t now = furi_get_tick();
    if (!tx_warning && (int32_t)(now - next_draw) >= 0) {
      if (notice && now - notice_start >= furi_ms_to_ticks(6000))
        notice = NULL;
      update(&app, &stats, &history, sf, (int)subghz_devices_get_rssi(radio),
             notice);
      view_port_update(view);
      next_draw = now + furi_ms_to_ticks(300);
    }
  }
  companion_set_tx(usb, false);
  if (!paused)
    subghz_devices_stop_async_rx(radio);
  subghz_devices_sleep(radio);
  subghz_devices_deinit();
  view_port_enabled_set(view, false);
  gui_remove_view_port(gui, view);
  view_port_free(view);
  furi_record_close(RECORD_GUI);
  traffic_stop(app.traffic);
  furi_mutex_free(app.lock);
  furi_message_queue_free(app.keys);
  furi_stream_buffer_free(app.pulses);
  return 0;
}
