/* SPDX-License-Identifier: AGPL-3.0-or-later
 * The card of link.cpp, but it is the goggles' own radio (radio.h). Built with -DOWN_RADIO. */
#include <chrono>
#include <cstdio>

#include <sys/resource.h>

#include "link.h"
extern "C" {
#include "radio.h"
}

namespace {

constexpr int kChannel = 161, kHeader = 24, kQosHeader = 26;

class OwnRadio : public maburgs::LinkCard {
  public:
    explicit OwnRadio(maburgs::BodyQueue &q) : queue_(q) {}
    ~OwnRadio() override { stop(); }

    bool open_and_start() override { return ready_ = !radio_open(on_packet, this); }
    void stop() override { ready_ = false, radio_close(); }
    bool ready() const override { return ready_; }
    bool alive() const override { return radio_running(); }
    maburgs::CardCaps caps() const override
    {
        maburgs::CardCaps c;
        c.valid = true, c.chip = "AR8030", c.gen = "goggles", c.tx_chains = c.rx_chains = 1;
        return c;
    }
    bool send_control(const std::vector<uint8_t> &body) override
    {
        std::vector<uint8_t> f = {0x40, 0, 0, 0, 255, 255, 255, 255, 255, 255, 0x57, 0x42, 0x75, 0x05, 0xd6, 0, 0x57, 0x42, 0x75, 0x05, 0xd6, 0};
        f.push_back(number_ << 4), f.push_back(number_ >> 4), number_++;
        f.insert(f.end(), body.begin(), body.end());
        return !radio_send(f.data(), f.size());
    }
    uint64_t rx_frames() const override { auto s = radio_get_stats(); return s.heard + s.others; }
    uint64_t foreign() const override { return radio_get_stats().others; }
    uint64_t tx_frames() const override { return radio_get_stats().sent; }
    uint64_t tx_fail() const override { auto s = radio_get_stats(); return s.late + s.withdrawn + s.too_old + s.too_long; }
    bool set_width(uint8_t channel, uint8_t width) override { return channel == kChannel && width == 20; }
    uint8_t channel() const override { return kChannel; }
    uint8_t width() const override { return 20; }
    int tuned_central() override { return -1; }
    bool can_scout() const override { return false; }
    bool retune(uint8_t channel) override { return channel == kChannel; }
    maburgs::ScoutEnergy read_energy(bool) override { return {}; }
    maburgs::ScoutEnergy read_energy_scout() override { return {}; }
    maburgs::ScoutFrames frames() const override { return {}; }

  private:
    static void on_packet(void *self, const rx_packet *p)
    {
        const int header = p->psdu[0] == 0x88 ? kQosHeader : kHeader; /* the drone's pictures are "QoS data" */
        if (p->length <= header + 4)
            return;
        mabur::node::RxBody m;
        m.mono_us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        m.phy_valid = false; /* we do not measure how strong it is */
        m.mac_seq = (p->psdu[22] | p->psdu[23] << 8) >> 4;
        m.tsfl = p->start / 20;
        m.mcs = p->mcs;
        drone_ldpc = p->ldpc;
        m.rx_channel = kChannel;
        m.body.assign(p->psdu + header, p->psdu + p->length - 4);
        static_cast<OwnRadio *>(self)->queue_.push(std::move(m));
    }
    maburgs::BodyQueue &queue_;
    bool ready_ = false;
    uint16_t number_ = 0;
};

} // namespace

UsbCard make_card(int channel, maburgs::BodyQueue &queue)
{
    if (channel != kChannel)
        throw std::runtime_error("the goggles' own radio only works on channel 161");
    return {std::make_unique<OwnRadio>(queue), [](int) { return radio_running() != 0; }}; /* its power is set before, and is always the same */
}

int link_stock() { return radio_stock() ? 3 : 0; }
int link_end()
{
    int bad = radio_close();
    auto s = radio_get_stats();
    rusage used;
    if (s.seconds > 1 && !getrusage(RUSAGE_SELF, &used))
        printf("cores: receiving %.2f, resample %.2f, find %.2f, demodulate %.2f, ldpc %.2f; all of this program %.2f\n", s.receiving / s.seconds,
               s.decoding[RX_RESAMPLE] / s.seconds, s.decoding[RX_FIND] / s.seconds, s.decoding[RX_DEMODULATE] / s.seconds, s.decoding[RX_LDPC] / s.seconds,
               (used.ru_utime.tv_sec + used.ru_stime.tv_sec + 1e-6 * (used.ru_utime.tv_usec + used.ru_stime.tv_usec)) / s.seconds);
    return bad ? 3 : 0;
}
void link_report()
{
    auto s = radio_get_stats();
    printf("radio: heard %ld, sent %ld, late %ld, withdrawn %ld, too old %ld, too long %ld; %ld samples lost, %lld skipped; gain %d, pauses of %d ms\n",
           s.heard, s.sent, s.late, s.withdrawn, s.too_old, s.too_long, s.lost, s.dropped, s.gain, s.pause_ms);
}
