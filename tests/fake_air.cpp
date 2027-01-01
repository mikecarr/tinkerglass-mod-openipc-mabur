/* Stands in for native/turns.c and the radio, for native/radio.c: the simulated drone of fake_link.cpp, but on the air, in real time. Its packets are made
 * with native/tx.c and come as the radio's samples; ours are read back from the samples for the transmitter. Ours are lost if they meet the
 * drone's, which hears nothing while it sends, and the radio hears nothing while it sends itself.
 * To $FAKE_LINK_LOG also: "gain 24", "sent" for each of ours on the air, and "met" if it met the drone's. */
#define FAKE_AIR
#include "fake_link.cpp"

#include <cmath>
#include <deque>
#include <future>
#include <random>

#include <sys/resource.h>
#include <unistd.h>

#ifdef __APPLE__ /* counts in bytes */
enum { MAXRSS_PER_KB = 1024 };
#else
enum { MAXRSS_PER_KB = 1 };
#endif
extern "C" {
#include "../native/rx.h"
#include "../native/turns.h"
#include "../native/tx.h"
}

struct turns {
  std::mutex mutex;
  turns_stats stats{};
  int64_t now = 0, at = 0;
  std::vector<int16_t> wave;
};

static std::vector<float> resampled(const std::vector<float>& in, double step, double turn) { /* pairs; `step`: samples of `in` for each new one */
  const int taps = 24, fine = 64;
  static std::vector<float> table;
  if (table.empty())
    for (int p = 0; p <= fine; ++p)
      for (int i = 0; i < taps; ++i) {
        double at = i - (taps / 2 - 1) - (double)p / fine, e = at / (taps / 2 + 1);
        table.push_back((std::abs(at) < 1e-9 ? 1 : std::sin(M_PI * at) / (M_PI * at)) * (0.5 + 0.5 * std::cos(M_PI * e)));
      }
  const int64_t count = in.size() / 2;
  std::vector<float> out;
  out.reserve(2 * (size_t)(count / step + 1));
  double c = 1, s = 0;
  const double c1 = std::cos(turn), s1 = std::sin(turn);
  for (int64_t n = 0; n * step < count; ++n) {
    double at = n * step;
    int64_t whole = (int64_t)at;
    const float* t = &table[taps * (int)std::lround((at - whole) * fine)];
    float re = 0, im = 0;
    for (int i = 0; i < taps; ++i) {
      int64_t k = whole - (taps / 2 - 1) + i;
      if (k >= 0 && k < count) re += t[i] * in[2 * k], im += t[i] * in[2 * k + 1];
    }
    out.push_back(re * c - im * s), out.push_back(re * s + im * c);
    const double next = c * c1 - s * s1;
    s = s * c1 + c * s1, c = next;
  }
  return out;
}

int turns_send(turns* t, const int16_t* iq, size_t count, int64_t at) {
  std::lock_guard<std::mutex> l(t->mutex);
  if (t->at || at - t->now < TURNS_AHEAD) return -1;
  t->wave.assign(iq, iq + 2 * count), t->at = at;
  return 0;
}
void turns_gain(turns* t, int steps) {
  std::lock_guard<std::mutex> l(t->mutex);
  say("gain %ld", steps);
  for (int& g : t->stats.gain) g = steps;
}
turns_stats turns_so_far(turns* t) {
  std::lock_guard<std::mutex> l(t->mutex);
  return t->stats;
}

static void heard(void* drone, const rx_packet* p) {
  if (p->status == RX_GOOD && p->length > 28) static_cast<FakeCard*>(drone)->send_control({p->psdu + 24, p->psdu + p->length - 4});
}

/* At once: whatever still waits is not worth waiting for. */
[[noreturn]] static void give_up(const char* why) {
  fprintf(stderr, "fake air: %s\n", why);
  _exit(99);
}

int turns_run(const turns_plan* plan, turns_stats* stats) {
  BodyQueue packets;
  FakeCard drone(packets, 161);
  std::vector<mabur::node::RxBody> batch;
  std::vector<float> air; /* from sample `from` on */
  std::vector<int16_t> block(2 * TURNS_BLOCK);
  std::deque<std::future<std::vector<float>>> waves;
  std::mt19937 random(1);
  std::normal_distribution<float> noise(0, 8);
  std::vector<float> noises(1 << 16);
  for (auto& n : noises) n = noise(random);
  turns t;
  for (int& g : t.stats.gain) g = plan->gain;
  const pid_t parent = getppid();
  rx* ears = rx_new(0, 0, heard, nullptr, &drone);
  int64_t from = 0, deaf_from = 0, deaf_to = 0, stops = value("stops=", 0) * TURNS_RATE;
  resampled({0, 0}, 1, 0); /* makes its table */
  drone.open_and_start();
  const uint64_t begin = now_us();
  while (!*plan->stopped && !(stops && t.now > stops)) {
    batch.clear();
    packets.drain(batch, 0);
    if (waves.size() + batch.size() > 60) give_up("this computer is too slow for it"); /* a third of a second; without a limit they once took all of a computer's memory */
    if (getppid() != parent) give_up("who started it is gone");
    for (auto& m : batch) {
      std::vector<uint8_t> f = {0x88, 0, 0, 0, 255, 255, 255, 255, 255, 255, 0x57, 0x42, 0x75, 0x05, 0xd6, 0, 0x57, 0x42, 0x75, 0x05, 0xd6, 0};
      f.push_back(m.mac_seq << 4), f.push_back(m.mac_seq >> 4), f.push_back(0), f.push_back(0);
      f.insert(f.end(), m.body.begin(), m.body.end());
      waves.push_back(std::async(std::launch::async, [f] { /* they take about half of the time they are on the air */
        std::vector<int16_t> iq(2 * TX_MOST_SAMPLES);
        int count = tx_packet(f.data(), f.size(), 300, iq.data());
        if (!count) fprintf(stderr, "fake drone: %zu bytes are too long\n", f.size()), abort();
        return resampled({iq.begin(), iq.begin() + 2 * count}, 20 / 22.4, -2 * M_PI * 0.5 / 22.4);
      }));
    }
    for (; !waves.empty() && waves.front().wait_for(std::chrono::seconds(0)) == std::future_status::ready; waves.pop_front()) {
      auto x = waves.front().get();
      air.resize(std::max<int64_t>(air.size(), 2 * (t.now + TURNS_BLOCK - from)) + 2 * 1120); /* 50 us between packets */
      air.insert(air.end(), x.begin(), x.end());
    }
    {
      std::lock_guard<std::mutex> l(t.mutex);
      const int64_t length = t.wave.size() / 2 * 22.4 / 24;
      if (t.at && t.now + TURNS_BLOCK > t.at + length) {
        bool met = false;
        for (int64_t k = std::max(t.at, from); k < t.at + length && 2 * (k - from) < (int64_t)air.size(); ++k) met |= std::abs(air[2 * (k - from)]) > 30;
        t.stats.sent++, say("sent");
        if (met) say("met");
        else {
          auto x = resampled({t.wave.begin(), t.wave.end()}, 24 / 20., 2 * M_PI * 0.5 / 20);
          x.resize(x.size() + 2 * 2000);
          rx_push_20m(ears, x.data(), x.size() / 2);
        }
        deaf_from = t.at, deaf_to = t.at + length, t.at = 0;
      }
    }
    for (int i = 0; i < TURNS_BLOCK; ++i) {
      const int64_t k = t.now + i;
      const size_t a = 2 * (k - from), n = (2 * k + (k >> 15) * 2 * 977) & 0xfffe;
      const bool deaf = k >= deaf_from && k < deaf_to;
      for (int j = 0; j < 2; ++j) block[2 * i + j] = std::lrint((deaf || a + j >= air.size() ? 0 : air[a + j]) + noises[n + j]);
    }
    { std::lock_guard<std::mutex> l(t.mutex); t.now += TURNS_BLOCK; }
    if (t.now - from > 10 * TURNS_BLOCK) {
      air.erase(air.begin(), air.begin() + std::min<int64_t>(air.size(), 2 * (t.now - 2 * TURNS_BLOCK - from)));
      from = t.now - 2 * TURNS_BLOCK;
    }
    plan->on_samples(plan->context, &t, block.data(), t.now - TURNS_BLOCK, 0);
    rusage used;
    if (t.stats.blocks++ % 200 == 0 && !getrusage(RUSAGE_SELF, &used) && used.ru_maxrss / MAXRSS_PER_KB > 1000000)
      give_up("more than 1 GB of memory used"); /* whatever the reason: native/radio.c and link.cpp are in this program too */
    const int64_t due = begin + t.now / 22.4, late = now_us() - due;
    if (late < 0) std::this_thread::sleep_for(std::chrono::microseconds(-late));
    if (late > 1000000) give_up("this computer is too slow for it"); /* the drone goes on in real time */
  }
  drone.stop();
  rx_free(ears);
  *stats = t.stats;
  return *plan->stopped ? 0 : -1;
}
