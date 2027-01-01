/* A card with a mabur drone behind it, for test_link.py: the messages are made by mabur's own code, the pictures come from $FAKE_PICTURES (H.265).
 * As the real one it sends no key picture unless asked to. What it is told and hears goes to $FAKE_LINK_LOG.
 * $FAKE_KEY: the drone's pairing key, 32 hexadecimal characters; else it has mabur's own.
 * $FAKE_LINK: "after=3 weak=1 gone=60 lose=30 lose_extra=31 lose_ack=1 deaf=1 rate=60 clock=4290000000", see below. */
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <mutex>
#include <thread>

#include "../native/link.h"
#include "body_gen.h"
#include "mabur/msp_source.h"
#include "mabur/rc_proto.h"

namespace rc = mabur::rc;
using maburgs::BodyQueue;

static double value(const char* name, double normal) {
  const char *all = getenv("FAKE_LINK"), *at = all ? strstr(all, name) : nullptr;
  return at ? atof(at + strlen(name)) : normal;
}

static void say(const char* format, long a = 0) {
  FILE* f = fopen(getenv("FAKE_LINK_LOG"), "a");
  fprintf(f, format, a), fputc('\n', f), fclose(f);
}

static uint64_t now_us() {
  return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

static std::vector<std::vector<uint8_t>> read_pictures() {
  std::ifstream f(getenv("FAKE_PICTURES"), std::ios::binary);
  std::vector<uint8_t> b((std::istreambuf_iterator<char>(f)), {});
  std::vector<std::vector<uint8_t>> all;
  size_t at = 0;
  bool slices = false;
  for (size_t i = 0; i + 6 < b.size(); ++i) {
    if (b[i] || b[i + 1] || b[i + 2] != 1) continue;
    int type = b[i + 3] >> 1 & 63;
    if (slices && ((type < 32 && b[i + 5] & 128) || (type >= 32 && type <= 35))) {
      size_t end = !b[i - 1] ? i - 1 : i;
      all.emplace_back(b.begin() + at, b.begin() + end);
      at = end, slices = false;
    }
    slices |= type < 32;
  }
  all.emplace_back(b.begin() + at, b.end());
  return all;
}

struct FakeCard : maburgs::LinkCard {
  BodyQueue& out;
  uint8_t ch;
  std::thread drone;
  std::mutex mutex;
  std::vector<std::vector<uint8_t>> heard;
  std::atomic<bool> stopping{false}, up{false}, open{false};
  std::atomic<uint64_t> sent{0};
  int tries = 0, opened = 0;
  FakeCard(BodyQueue& q, uint8_t c) : out(q), ch(c) {}
  ~FakeCard() override { stop(); }

  void body(std::vector<uint8_t> b, uint16_t& seq) {
    mabur::node::RxBody m;
    m.mono_us = now_us();
    m.crc_ok = m.phy_valid = true;
    m.rx_channel = ch;
    m.rssi[0] = m.rssi[1] = 60, m.snr[0] = m.snr[1] = 40, m.mcs = 0;
    m.mac_seq = seq++ & 4095;
    m.body = std::move(b);
    out.push(std::move(m));
  }

  void fly() {
    auto pictures = read_pictures();
    mabur::UepEncoder encoder(gen_layers(), 15);
    uint16_t seq = 0, number = 0, telem = 0;
    mabur::MspSource osd({}, [&](const uint8_t* b, size_t n) { body({b, b + n}, seq); });
    uint32_t us = (uint32_t)value("clock=", 0), rcfs = 0;
    int epoch = 0, gone = opened == 1 ? value("gone=", 0) : 0;
    size_t at = 1; /* not the key picture */
    bool key = false, linked = false;
    const char* own = getenv("FAKE_KEY");
    const mabur::LinkKey pairing = own ? mabur::parse_key_hex(own).value() : mabur::kDefaultLinkKey;
    for (long n = 1; !stopping && !(gone && n > gone); ++n) {
      std::this_thread::sleep_for(std::chrono::microseconds((int)(1e6 / value("rate=", 60))));
      std::vector<std::vector<uint8_t>> messages;
      { std::lock_guard<std::mutex> l(mutex); messages.swap(heard); }
      for (auto& f : messages) {
        int type = std::max(rc::frame_type(f.data(), f.size()), rc::frozen_type(f.data(), f.size()));
        say("heard %ld", type);
        if (value("deaf=", 0)) continue;
        if (auto d = rc::parse_disc(f.data(), f.size()); d) { /* every time, as the real one: an answer can get lost */
          rc::DiscAck a;
          bool ours = rc::verify_control(f.data(), f.size(), pairing, rc::TagCtx{});
          a.vrx_nonce = d->vrx_nonce, a.vtx_nonce = 7, a.channel = ch, a.seq = d->seq;
          if (!ours) a.vtx_nonce = 0, a.flags = rc::kAckKeyMismatch;
          static int acks;
          if (acks++ < value("lose_ack=", 0)) say("lost an answer");
          else body(rc::pack_disc_ack(a, pairing), seq);
          linked |= ours;
        }
        if (auto r = rc::parse_rcf(f.data(), f.size())) {
          rcfs++;
          say("hop %ld", r->hop_ch);
          if (r->idr_epoch != epoch) key = true, epoch = r->idr_epoch;
        }
      }
      if (linked && n % 6 == 0) {
        rc::Telem t;
        t.tlm_seq = ++telem, t.state = 2, t.rcf_rx = rcfs, t.width = 40; /* as our drone's: mabur would change it */
        t.chip_caps = rc::CAP_TELEMETRY | rc::CAP_CALIBRATE | rc::CAP_MAVLINK;
        body(rc::pack_telem(t), seq);
      }
      if (n % 30 == 0) {
        std::vector<uint8_t> s, text = {mabur::MSP_DP_DRAW_STRING, 0, 0, 0, 'H', 'I'};
        const uint8_t clear = mabur::MSP_DP_CLEAR, draw = mabur::MSP_DP_DRAW_SCREEN;
        mabur::msp_append_message(s, mabur::MSP_CMD_DISPLAYPORT, &clear, 1);
        mabur::msp_append_message(s, mabur::MSP_CMD_DISPLAYPORT, text.data(), text.size());
        mabur::msp_append_message(s, mabur::MSP_CMD_DISPLAYPORT, &draw, 1);
        osd.on_serial_bytes(s.data(), s.size(), now_us() / 1000);
      }
      int layer = number & 1;
      if (key && !layer) say("key %ld", n), at = 0, key = false;
      const auto& p = pictures[at];
      at = at + 1 < pictures.size() ? at + 1 : 1;
      std::vector<uint8_t> unit(mabur::framewire::kFrameHdrLen + p.size());
      mabur::framewire::FrameHdr h;
      h.frame_id = number++, h.pts_us = us += 16667;
      h.flags = at == 1 ? mabur::framewire::kFlagIdr : 0;
      mabur::framewire::pack_frame_hdr(h, unit.data());
      memcpy(unit.data() + mabur::framewire::kFrameHdrLen, p.data(), p.size());
      bool lost = (number > value("lose=", 1e9) && !layer) || (number > value("lose_extra=", 1e9) && layer);
      static int done; /* several extra ones, as what follows may repair a single one */
      if (lost && done < (layer ? 4 : 1)) done++, say(layer ? "lost an extra" : "lost");
      else lost = false;
      int part = 0;
      for (auto& b : encoder.add_frame(layer, unit.data(), unit.size(), now_us() / 1000)) {
        if (lost && part++) seq++; /* its first packet comes */
        else body(std::move(b.body), seq);
      }
    }
    up = false;
  }

  bool open_and_start() override {
    if (tries++ < value("after=", 0)) return false;
    say("open %ld", ch), opened++;
    stopping = false, open = up = true;
    drone = std::thread([this] { fly(); });
    return true;
  }
  void stop() override {
    stopping = true;
    if (drone.joinable()) drone.join();
    if (open) say("closed");
    open = up = false;
  }
  bool ready() const override { return open; }
  bool alive() const override { return up; }
  maburgs::CardCaps caps() const override {
    maburgs::CardCaps c;
    c.valid = c.fast_retune = c.fa_ok = c.igi_ok = c.nhm_ok = c.snr_ok = true, c.chip = "RTL8812A", c.gen = "jaguar1", c.tx_chains = c.rx_chains = 2;
    return c;
  }
  uint64_t rx_frames() const override { return 0; }
  uint64_t foreign() const override { return 0; }
  bool send_control(const std::vector<uint8_t>& b) override {
    std::lock_guard<std::mutex> l(mutex);
    heard.push_back(b), sent++;
    return true;
  }
  uint64_t tx_frames() const override { return sent; }
  uint64_t tx_fail() const override { return 0; }
  bool set_width(uint8_t c, uint8_t w) override { say("width %ld", w); ch = c; return true; }
  uint8_t channel() const override { return ch; }
  uint8_t width() const override { return 20; }
  int tuned_central() override { return -1; }
  bool can_scout() const override { return true; }
  bool retune(uint8_t c) override { say("tuned %ld", c); ch = c; return true; }
  maburgs::ScoutEnergy read_energy(bool) override { return {}; }
  maburgs::ScoutEnergy read_energy_scout() override { return {}; }
  maburgs::ScoutFrames frames() const override { return {}; }
};

#ifndef FAKE_AIR
UsbCard make_card(int channel, BodyQueue& queue) {
  auto card = std::make_unique<FakeCard>(queue, channel);
  auto* c = card.get();
  return {std::move(card), [c](int power) { say("power %ld", power); (void)c; return !value("weak=", 0); }};
}
#endif
