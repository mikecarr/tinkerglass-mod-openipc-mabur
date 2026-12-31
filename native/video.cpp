#include "video.h"

#include <cstdio>
#include <exception>
#include <memory>
#include <vector>

#include "mabur/msp_dp.h"
#include "msp_sink.h"
#include "rx_path.h"

struct video {
  void (*on_picture)(void*, const picture*);
  void* context;
  uint64_t us = 0, heard = 0;
  std::vector<uint8_t> data;
  mabur::framewire::FrameHdr head;
  maburgs::Config config;
  std::unique_ptr<maburgs::RxPath> path;
  void (*on_osd)(void*, int, int, const uint16_t*) = nullptr;
  void* osd_context = nullptr;
  uint64_t osd_heard = 0;
  std::unique_ptr<maburgs::MspSink> osd;
  mabur::MspParser parser;
  mabur::MspScreen screen;

  void add(const uint8_t* d, size_t n) { data.insert(data.end(), d, d + n); }
  void end(bool whole) {
    int key = 0;
    for (size_t i = 0; i + 3 < data.size(); ++i)
      if (!data[i] && !data[i + 1] && data[i + 2] == 1) {
        int type = data[i + 3] >> 1 & 63;
        key |= type >= 16 && type <= 21;
      }
    picture p = {data.data(), int(data.size()), key, whole, head.pts_us, head.frame_id, 0};
    on_picture(context, &p);
  }
};

static void start_osd(video* p) {
  if (!p->on_osd)
    return;
  p->parser = {};
  p->osd = std::make_unique<maburgs::MspSink>(p->config.msp.symbol_size, p->config.msp.window, [p](const uint8_t* d, size_t n) {
    for (auto& m : p->parser.feed(d, n))
      if (p->screen.apply(m)) {
        p->osd_heard = p->us;
        p->on_osd(p->osd_context, p->screen.rows(), p->screen.cols(), p->screen.cells().data());
      }
  });
  p->path->agg().set_msp_sink([p](const uint8_t* b, size_t n, uint64_t us) { p->osd->on_body(b, n, us / 1000); });
}

/* Better no numbers than old ones */
static void expire_osd(video* p) {
  if (!p->osd_heard || p->us < p->osd_heard + 5000000)
    return;
  p->osd_heard = 0;
  p->osd->tick(p->us / 1000);
  std::vector<uint16_t> none(p->screen.cells().size());
  p->on_osd(p->osd_context, p->screen.rows(), p->screen.cols(), none.data());
}

static void start(video* p) {
  auto add = [p](const uint8_t* d, size_t n) { p->add(d, n); };
  p->path = std::make_unique<maburgs::RxPath>(
      p->config, 1, maburgs::RxPath::Opts{.session_gate = false, .adaptive_gap = false, .arrival_meta = false},
      maburgs::FrameStream::Callbacks{
          [p](const mabur::framewire::FrameHdr& h, uint8_t, uint8_t) { p->data.clear(); p->head = h; }, add,
          [p](bool whole, const maburgs::AuLatMeta&) { p->end(whole); }, add},
      maburgs::RxPath::Clock{[p] { return p->us / 1000; }, [p] { return p->us; }});
  start_osd(p);
}

video* video_new(const char* config, void (*on_picture)(void*, const picture*), void* context) try {
  auto v = std::make_unique<video>();
  v->on_picture = on_picture;
  v->context = context;
  v->config = maburgs::load_config(config);
  start(v.get());
  return v.release();
} catch (const std::exception& e) {
  fprintf(stderr, "%s: %s\n", config, e.what());
  return nullptr;
}

void video_on_osd(video* v, void (*on_osd)(void*, int, int, const uint16_t*), void* context) {
  v->on_osd = on_osd;
  v->osd_context = context;
  start_osd(v);
}

void video_packet(video* v, uint64_t us, uint16_t number, const uint8_t* body, int bytes) {
  /* The drone may have restarted and count from 0 again. mabur notices that only if it had counted far. */
  if (v->heard && us - v->heard > 1000000)
    start(v);
  v->heard = us;
  mabur::node::RxBody m;
  m.mono_us = v->us = us;
  m.mac_seq = number;
  m.body.assign(body, body + bytes);
  v->path->on_rx_body(m);
  v->path->poll(us / 1000);
  expire_osd(v);
}

void video_poll(video* v, uint64_t us) {
  v->us = us;
  v->path->poll(us / 1000);
  expire_osd(v);
}

void video_free(video* v) { delete v; }
