/* SPDX-License-Identifier: GPL-2.0-or-later
 * Talks with the mabur drone through a USB Wi-Fi card, with mabur-ground's own engine, and hands pictures and OSD on (link.h).
 *
 *   link [-c CHANNEL] [-P POWER] [-W SECONDS]    -P: transmit power, 0 to 63 in steps of about 0.5 dB, -W: how long to wait for the card
 *
 * With a maburgs.toml or a mabur.key (the drone's pairing key) in the SD card's folder it uses those: see link.h.
 *
 * As `link_own` it uses the goggles' own radio instead of a card (link_own.cpp), on channel 161 only; `link_own stock` gives it back to DJI's software.
 *
 * It sends only what the drone needs to fly the picture: search, feedback and repeats. mabur-ground would also change the drone's settings
 * (its channel width, to ours) and move it to another channel; Guard keeps all that from the card. */
#include <fcntl.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fstream>
#include <optional>
#include <random>
#include <stdexcept>
#include <thread>

#include "card_roster.h"
#include "config.h"
#include "gs_core.h"
#include "link.h"
#include "mabur/msp_dp.h"
#include "mabur/rc_proto.h"

namespace rc = mabur::rc;

#ifdef OWN_RADIO
constexpr bool own_radio = true;
#else
constexpr bool own_radio = false;
int link_end() { return 0; }
int link_stock() { return 2; }
void link_report() {}
#endif

static volatile sig_atomic_t stopped;
static void stop(int) { stopped = 1; }

static uint64_t now_us()
{
    return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
static uint64_t now_ms() { return now_us() / 1000; }

/* The card, but it sends only with the wanted power, and only what changes nothing for good. */
class Guard : public maburgs::LinkCard {
  public:
    Guard(UsbCard c, int channel, int power) : usb_(std::move(c)), card_(*usb_.card), channel_(channel), power_(power) {}
    bool open_and_start() override
    {
        powered_ = false;
        if (!card_.open_and_start())
            return false;
        opened_ = true;
        powered_ = usb_.set_power(power_);
        if (!powered_) {
            printf("link: the transmit power cannot be set, so nothing is sent\n");
            refused_ = true;
            card_.stop();
        }
        return powered_;
    }
    bool send_control(const std::vector<uint8_t> &f) override
    {
        if (!powered_)
            return false;
        if (!harmless(f)) {
            blocked_++;
            return true; /* as if it got lost on its way */
        }
        return card_.send_control(f);
    }
    bool refused() const { return refused_; }
    bool opened() const { return opened_; }
    uint64_t blocked() const { return blocked_; }

    void stop() override { card_.stop(); }
    bool ready() const override { return card_.ready(); }
    bool alive() const override { return card_.alive(); }
    maburgs::CardCaps caps() const override { return card_.caps(); }
    void tick(uint64_t ms) override { card_.tick(ms); }
    uint64_t rx_frames() const override { return card_.rx_frames(); }
    uint64_t foreign() const override { return card_.foreign(); }
    uint64_t tx_frames() const override { return card_.tx_frames(); }
    uint64_t tx_fail() const override { return card_.tx_fail(); }
    bool set_width(uint8_t channel, uint8_t width) override { return channel == channel_ && card_.set_width(channel, width); }
    uint8_t channel() const override { return card_.channel(); }
    uint8_t width() const override { return card_.width(); }
    int tuned_central() override { return card_.tuned_central(); }
    bool can_scout() const override { return false; } /* no looking around on other channels */
    bool retune(uint8_t channel) override { return channel == channel_ && card_.retune(channel); }
    maburgs::ScoutEnergy read_energy(bool nhm) override { return card_.read_energy(nhm); }
    maburgs::ScoutEnergy read_energy_scout() override { return card_.read_energy_scout(); }
    maburgs::ScoutFrames frames() const override { return card_.frames(); }
    bool arm_nhm_busy(uint16_t period) override { return card_.arm_nhm_busy(period); }
    maburgs::NhmBusyRead read_nhm_busy() override { return card_.read_nhm_busy(); }

  private:
    bool harmless(const std::vector<uint8_t> &f) const
    {
        if (rc::frozen_type(f.data(), f.size()) == rc::T_DISC || rc::frame_type(f.data(), f.size()) == rc::T_NACK)
            return true;
        auto r = rc::parse_rcf(f.data(), f.size()); /* neither to another channel, nor anything about the drone's recorder */
        return r && (!r->hop_ch || r->hop_ch == channel_) && !(r->rec & rc::kRecKnown);
    }
    UsbCard usb_;
    maburgs::LinkCard &card_;
    const int channel_, power_;
    std::atomic<bool> powered_{false};
    std::atomic<uint64_t> blocked_{0};
    bool refused_ = false, opened_ = false;
};

/* To the picture program. It must not be able to hold us up: what does not fit is left out, and the missing number tells it. */
class Out {
  public:
    explicit Out(int fd) : fd_(fd) {}
    void add(link_head h, const void *data)
    {
        if (fd_ < 0)
            return;
        if (waiting_.size() - at_ + sizeof h + h.bytes > LINK_LARGEST) {
            left_out++;
            return;
        }
        const uint8_t *p = reinterpret_cast<const uint8_t *>(&h), *d = static_cast<const uint8_t *>(data);
        waiting_.insert(waiting_.end(), p, p + sizeof h);
        waiting_.insert(waiting_.end(), d, d + h.bytes);
        flush();
    }
    void flush()
    {
        while (at_ < waiting_.size()) {
            ssize_t n = write(fd_, waiting_.data() + at_, waiting_.size() - at_);
            if (n <= 0)
                break;
            at_ += n;
        }
        if (at_ == waiting_.size())
            waiting_.clear(), at_ = 0;
        else if (at_ > 1 << 20)
            waiting_.erase(waiting_.begin(), waiting_.begin() + at_), at_ = 0;
    }
    bool wants_key()
    {
        char b[64];
        return fd_ >= 0 && read(fd_, b, sizeof b) > 0;
    }
    long left_out = 0;

  private:
    int fd_;
    std::vector<uint8_t> waiting_;
    size_t at_ = 0;
};

std::atomic<int> drone_ldpc{-1};

/* What the pilot sees about the link, once a second: mabur's own display (gs_compact.h in mabur-ground), with its icons. What we cannot measure is left out. */
class Stats {
  public:
    void packet(const mabur::node::RxBody &m)
    {
        static const double mbit[] = {6.5, 13, 19.5, 26, 39, 52, 58.5, 65};
        if (m.mcs < 8)
            speeds_[m.mcs]++, air_us_ += 40 + 8 * (m.body.size() + 30) / mbit[m.mcs];
        for (int i = 0; i < 2 && m.phy_valid; i++)
            strength_[i] = std::max<int>(strength_[i], m.rssi[i]), clear_[i] = std::max<int>(clear_[i], m.snr[i]);
    }
    void picture(size_t bytes, uint64_t now)
    {
        double pause = now - last_;
        if (last_ && pause_ >= 0 && pause < 1000)
            uneven_ += (std::abs(pause - pause_) - uneven_) / 16;
        pause_ = last_ && pause < 1000 ? pause : -1, last_ = now;
        pictures_++, bytes_ += bytes;
    }
    std::string lines(int channel, bool linked, const mabur::rc::Telem *t, std::optional<double> lost, std::optional<double> missing, double seconds, uint64_t sent)
    {
        int mcs = std::max_element(speeds_, speeds_ + 8) - speeds_;
        t = linked ? t : nullptr;
        std::string a = text("\U000F05A9 %d", channel), b = text("\U000F04C5 %.1f", 8e-6 * bytes_ / seconds);
        a += speeds_[mcs] ? text("\t\U000F066A %d/20%s", mcs, drone_ldpc > 0 ? " LDPC" : "") : "\t\U000F066A --";
        b += std::string("\t\U000F0A24 ") + static_cast<char>(LINK_SIZE);
        a += text("\t\U000F07AF %.0f%%", std::min(100., 1e-4 * air_us_ / seconds));
        b += text("\t\U000F0230 %.0f", pictures_ / seconds);
        if (strength_[0] || strength_[1]) { /* only a card knows that */
            a += text("\t\U000F04A2 %d/%d", strength_[0] - 110, strength_[1] - 110) + text("\t\U000F147D %d/%d", clear_[0], clear_[1]);
            b += text("\t\U000F0430 %.1f", uneven_) + loss(lost, missing);
        }
        a += t && t->soc_temp_c > -128 ? text("\t\U000F050F %d", t->soc_temp_c) : "\t\U000F050F --";
        if (!strength_[0] && !strength_[1])
            b += text("\t\U000F0430 %.1f", uneven_) + loss(lost, missing);
        /* how much of what we sent in about the last 3 s the drone has heard, and how strongly; it counts on from earlier sessions */
        if (!t) {
            sent_ = 0, share_ = -1;
        } else if (!sent_ || sent - sent_ >= 60) {
            share_ = sent_ ? std::min(100., 100. * static_cast<uint32_t>(t->rcf_rx - heard_) / (sent - sent_)) : share_;
            heard_ = t->rcf_rx, sent_ = sent;
        }
        a += share_ >= 0 ? text("\t\U000F005D %.0f%%", share_) : "\t\U000F005D --";
        if (t)
            a += text(" %d", std::max<int>(t->up_rssi[0], t->up_rssi[1]) - 110);
        std::fill(speeds_, speeds_ + 8, 0);
        air_us_ = 0, pictures_ = 0, bytes_ = 0;
        strength_[0] = strength_[1] = 0, clear_[0] = clear_[1] = -99;
        return a + "\n" + b;
    }

  private:
    template <class... T> static std::string text(const char *format, T... values)
    {
        char b[60];
        snprintf(b, sizeof b, format, values...);
        return b;
    }
    static std::string loss(std::optional<double> lost, std::optional<double> missing) /* before and after the repair, in percent */
    {
        return "\t\U000F033A " + (lost ? text("%.1f", 100 * *lost) : "--") + "/" + (missing ? text("%.1f", 100 * *missing) : "--");
    }
    int speeds_[8] = {}, strength_[2] = {}, clear_[2] = {-99, -99};
    double air_us_ = 0, uneven_ = 0, pause_ = -1, share_ = -1;
    long pictures_ = 0;
    size_t bytes_ = 0;
    uint64_t last_ = 0, sent_ = 0;
    uint32_t heard_ = 0;
};

static bool number(const char *text, int least, int most, int *n)
{
    char *end;
    long v = strtol(text, &end, 10);
    *n = v;
    return end != text && !*end && v >= least && v <= most;
}

/* Does this file set a pairing key, or name a file for it other than the usual one? */
static bool has_own_key(const std::string &file)
{
    std::ifstream in(file);
    for (std::string line; std::getline(in, line);) {
        size_t at = line.find_first_not_of(" \t");
        if (at != std::string::npos && !line.compare(at, 3, "key") && line.find("\"/etc/mabur.key\"") == std::string::npos)
            return true;
    }
    return false;
}

/* The SD card's files go first. A mistake in maburgs.toml gives the normal settings, but one about the pairing key ends the program:
 * mabur's own key is known to everybody, so it must not replace another one unnoticed. */
static maburgs::Config read_settings()
{
    const char *normal = getenv("LIVEVIDEO_CONFIG"), *sd = getenv("LIVEVIDEO_SD");
    const std::string folder = sd ? sd : LINK_SD, own = folder + "/maburgs.toml", key = folder + "/mabur.key";
    maburgs::Config config;
    mabur::KeyLoad pairing = mabur::load_key_file(key);
    bool found = !access(own.c_str(), F_OK), used = false;
    if (found) {
        try {
            config = maburgs::load_config(own);
            if (maburgs::derived_width(config.link) != 20)
                throw std::runtime_error("40 MHz does not work here");
            used = true;
        } catch (const std::exception &e) {
            if (pairing.is_default && has_own_key(own))
                throw std::runtime_error(own + " has a mistake and a pairing key of its own: nothing is sent");
            printf("link: %s\n", e.what());
        }
    }
    if (!used)
        config = maburgs::load_config(normal ? normal : "maburgs.toml");
    if (!pairing.is_default)
        config.link.key = pairing.key, config.link.key_is_default = false;
    printf("link: mabur's settings: %s\n", used ? "from the SD card" : found ? "the normal ones, as the SD card's have a mistake" : "the normal ones");
    printf("link: pairing key: %s\n", !pairing.is_default ? "from the SD card" : config.link.key_is_default ? "mabur's own, known to everybody" : "from maburgs.toml");
    return config;
}

/* Our own receiver reads only the two slowest speeds, so the drone must not be asked for others. */
static void limit_speed(maburgs::Config &config)
{
    auto &link = config.link;
    auto &steps = link.ladder_cfg.ladder;
    steps.erase(std::remove_if(steps.begin(), steps.end(), [](const auto &s) { return s.mcs > 1 || s.bw != 20; }), steps.end());
    if (steps.empty() || link.static_mcs > 1)
        throw std::runtime_error("maburgs.toml has no speed that the goggles' own radio can receive (MCS 0 or 1)");
}

static int run(int channel, int power, int wait)
{
    const char *ends = getenv("LIVEVIDEO_LINK");
    int mine = -1, theirs = -1;
    if (ends && sscanf(ends, "%d,%d", &mine, &theirs) == 2) {
        close(theirs);
        fcntl(mine, F_SETFL, O_NONBLOCK);
    }
    maburgs::Config config = read_settings();
    config.radio.channels = {static_cast<uint8_t>(channel)};
    config.radio.pin = channel;
    config.radio.relays.clear();
    if (own_radio)
        limit_speed(config);

    maburgs::BodyQueue queue;
    Guard card(make_card(channel, queue), channel, power);
    for (uint64_t start = now_ms(); !card.open_and_start(); usleep(200000))
        if (stopped || card.refused() || own_radio || now_ms() - start >= wait * 1000ull) {
            if (!card.opened() && !own_radio)
                printf("link: no card (RTL8812AU) found, or it cannot be used\n");
            return !stopped;
        }
    printf("link: the %s is ready, channel %d\n", own_radio ? "radio" : "card", channel);

    Out out(mine);
    Stats stats;
    long pictures = 0, damaged = 0, osds = 0;
    std::vector<uint8_t> data;
    link_head head = {};
    mabur::MspParser parser;
    mabur::MspScreen screen;
    uint64_t osd_heard = 0;
    auto show_osd = [&](const std::vector<uint16_t> &cells) {
        link_head h = {};
        h.kind = LINK_OSD, h.rows = screen.rows(), h.cols = screen.cols(), h.bytes = 2 * cells.size();
        out.add(h, cells.data());
    };

    std::random_device random;
    maburgs::GsHost host;
    host.video.begin_frame = [&](const mabur::framewire::FrameHdr &h, uint8_t layer, uint8_t) {
        data.clear();
        head = {};
        head.kind = LINK_PICTURE, head.extra = layer != 0, head.pts_us = h.pts_us, head.number = h.frame_id;
    };
    host.video.frame_data = host.video.frame_tail = [&](const uint8_t *d, size_t n) { data.insert(data.end(), d, d + n); };
    host.video.end_frame = [&](bool whole, const maburgs::AuLatMeta &) {
        pictures++, damaged += !whole;
        stats.picture(data.size(), now_ms());
        head.whole = whole, head.bytes = data.size();
        out.add(head, data.data());
    };
    host.link_session_started = [] {};
    host.log = [](const std::string &line) {
        if (line.rfind("stats:", 0))
            printf("%s\n", line.c_str());
    };
    host.mav_to_peer = [](const uint8_t *, size_t) {};
    host.msp_out = [&](const uint8_t *d, size_t n) {
        for (auto &m : parser.feed(d, n))
            if (screen.apply(m)) {
                osds++, osd_heard = now_us();
                show_osd(screen.cells());
            }
    };
    host.poll_cal = host.poll_mav = [] {};
    host.poll_ctl = [&](uint64_t) {};
    host.counters = [] { return maburgs::HostCounters{}; };
    host.now_ms = now_ms, host.now_us = now_us;
    host.sleep_ms = [](int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); };
    host.random_u32 = [&] { return static_cast<uint32_t>(random()); };
    host.store_channel = [](uint8_t) { return true; };
    maburgs::GsLogs logs;
    maburgs::GsOpts options;
    options.store_name = "nothing";
    options.cal_log_path = "none";
    maburgs::GsCore core(config, channel, 1, {&card}, host, logs, options);
    core.msp_start(config.msp);
    maburgs::CardRoster::Opts again;
    again.log = [](const std::string &line) { printf("link: %s\n", line.c_str()); };
    maburgs::CardRoster roster({&card}, again);

    uint64_t begin = now_ms(), next = begin + 1000, told = begin;
    std::vector<mabur::node::RxBody> batch;
    while (!stopped && !card.refused() && !(own_radio && !card.alive())) { /* a card may come back, our radio does not */
        roster.pass(core, now_ms());
        core.begin_pass(now_ms());
        batch.clear();
        queue.drain(batch, 5);
        uint64_t drained = now_us();
        for (auto &m : batch)
            stats.packet(m), core.on_rx(m, drained);
        core.tick(now_ms(), false);
        out.flush();
        if (out.wants_key())
            core.player_refresh("resync", now_ms());
        if (osd_heard && now_us() > osd_heard + 5000000) { /* better no numbers than old ones */
            osd_heard = 0;
            show_osd(std::vector<uint16_t>(screen.cells().size()));
        }
        if (now_ms() >= next) {
            next += 1000;
            static const char *const states[] = {"linked", "searching", "WRONG KEY", "OTHER VERSION"};
            auto sent = core.tx_counts();
            printf("link %5.1f s: %s; pictures %ld, %ld damaged, %ld left out; osd %ld; sent %llu, %llu blocked", 1e-3 * (now_ms() - begin),
                   states[static_cast<int>(core.vrx_controller().link_state())], pictures, damaged, out.left_out, osds,
                   (unsigned long long)card.tx_frames(), (unsigned long long)card.blocked());
            if (auto &t = core.telem())
                printf("; the drone heard %u of %llu, strength %d %d, %d kbit/s%s%s", t->rcf_rx, (unsigned long long)sent.rcf, t->up_rssi[0] - 110,
                       t->up_rssi[1] - 110, t->cmd_kbps, t->flags & 128 ? ", low power" : "", t->flags & 1 ? ", no extra pictures" : "");
            printf("\n");
            auto &telem = core.telem();
            maburgs::StatsInput more;
            core.fill_stats(more, now_ms());
            auto text = stats.lines(channel, static_cast<int>(core.vrx_controller().link_state()) == 0, telem ? &*telem : nullptr, more.pre_fec_loss,
                                    more.residual_loss, 1e-3 * (now_ms() - told), sent.rcf);
            told = now_ms();
            link_head h = {};
            h.kind = LINK_STATS, h.bytes = text.size();
            out.add(h, text.data());
            link_report();
        }
    }
    core.shutdown();
    card.stop();
    return card.refused() || (own_radio && !stopped);
}

int main(int argc, char **argv)
{
    int channel = 64, power = LINK_POWER, wait = 60, ok = 1;
    for (int c; (c = getopt(argc, argv, "c:P:W:")) != -1;)
        ok &= c == 'c' ? number(optarg, 1, 177, &channel) : c == 'P' ? number(optarg, 0, LINK_MAX_POWER, &power) : c == 'W' && number(optarg, 0, 300, &wait);
    bool stock = own_radio && argc == 2 && !strcmp(argv[1], "stock");
    if (!stock && (!ok || optind != argc))
        return fprintf(stderr, "link [-c CHANNEL] [-P POWER] [-W SECONDS]\n"), 2;
    setvbuf(stdout, nullptr, _IOLBF, 0);
    if (stock)
        return link_stock();
    signal(SIGPIPE, SIG_IGN), signal(SIGHUP, SIG_IGN);
    signal(SIGTERM, stop), signal(SIGINT, stop);
    int result = 1;
    try {
        result = run(channel, power, wait);
    } catch (const std::exception &e) {
        fprintf(stderr, "link: %s\n", e.what());
    }
    int given_back = link_end();
    return given_back ? given_back : result;
}
