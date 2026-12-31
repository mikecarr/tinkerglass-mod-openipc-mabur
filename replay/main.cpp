// Feeds recorded mabur packets into mabur's receive path; writes the video it returns.
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>
#include "rx_path.h"
int main(int, char** a) {
  maburgs::Config cfg = maburgs::load_config(a[1]);
  FILE* in = fopen(a[2], "rb"); FILE* out = fopen(a[3], "wb");
  if (!in || !out) return 2;
  uint64_t us = 0; std::vector<uint8_t> au; uint8_t sid = 0, flags = 0; uint32_t pts = 0;
  int n = 0; std::map<int, int> nals;
  auto add = [&](const uint8_t* d, size_t k) { au.insert(au.end(), d, d + k); };
  maburgs::RxPath rx(cfg, 1, {.session_gate = false, .adaptive_gap = false, .arrival_meta = false},
    {[&](const mabur::framewire::FrameHdr& h, uint8_t s, uint8_t) { au.clear(); sid = s; flags = h.flags; pts = h.pts_us; },
     add,
     [&](bool ok, const maburgs::AuLatMeta&) {
       std::string t;
       for (size_t i = 0; i + 4 < au.size(); ++i)
         if (!au[i] && !au[i + 1] && au[i + 2] == 1) { int k = au[i + 3] >> 1 & 63; ++nals[k]; t += std::to_string(k) + " "; }
       printf("%7.1f ms frame %d sid %d flags %02x pts %u %zu bytes %s nal %s\n", us / 1e3, n++, sid, flags, pts, au.size(), ok ? "whole" : "CUT", t.c_str());
       fwrite(au.data(), 1, au.size(), out);
     },
     add},
    {[&] { return us / 1000; }, [&] { return us; }});
  rx.set_log([](const std::string& l) { fprintf(stderr, "%s\n", l.c_str()); }, false);
  uint8_t h[14];
  while (fread(h, 1, 14, in) == 14) {
    uint32_t len; uint16_t seq; memcpy(&len, h, 4); memcpy(&us, h + 4, 8); memcpy(&seq, h + 12, 2);
    if (len > 4096) return 3;
    mabur::node::RxBody m; m.mono_us = us; m.mac_seq = seq; m.body.resize(len);
    if (fread(m.body.data(), 1, len, in) != len) break;
    rx.on_rx_body(m); rx.poll(us / 1000);
  }
  us += 1000000; rx.poll(us / 1000);
  fclose(out);
  for (auto& [k, v] : nals) printf("nal type %d: %d\n", k, v);
  for (int s = 0; s < 2; ++s) { auto t = rx.agg().decoder().stats(s);
    printf("stream %d bodies %llu recovered %llu abandoned %llu packets %llu\n", s, (unsigned long long)t.bodies, (unsigned long long)t.syms_recovered, (unsigned long long)t.syms_abandoned, (unsigned long long)t.packets_out); }
  printf("clean %llu truncated %llu dropped %llu bad %llu\n", (unsigned long long)rx.frames().frames_clean(), (unsigned long long)rx.frames().frames_truncated(), (unsigned long long)rx.frames().frames_dropped(), (unsigned long long)rx.frames().bad_fragments());
}
