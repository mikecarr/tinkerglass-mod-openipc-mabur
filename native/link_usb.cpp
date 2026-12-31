/* SPDX-License-Identifier: GPL-2.0-or-later
 * The card of link.cpp: an RTL8812AU, with mabur-ground's use of OpenIPC's driver devourer. */
#include <cstdio>
#include <exception>

#include "RtlJaguarDevice.h"
#include "link.h"
#include "radio_frontend.h"

UsbCard make_card(int channel, maburgs::BodyQueue &queue)
{
    maburgs::RadioFrontend::Cfg c;
    c.channel = channel;
    c.ids = {{0x0bda, 0x8812}, {0x0bda, 0x881a}};
    auto card = std::make_unique<maburgs::RadioFrontend>(c, queue);
    auto *front = card.get();
    return {std::move(card), [front](int power) {
                try {
                    IRtlRadio *radio = front->debug_radio();
                    radio->SetTxPowerIndexOverride(power);
                    auto s = radio->GetTxPowerState();
                    printf("link: transmit power %d; the card says %d, %d%s\n", power, s.ofdm_index, s.mcs7_index, s.hw_readback ? "" : ", but not from its registers");
                    return s.valid && s.hw_readback && s.flat_index == power && s.ofdm_index == power && s.mcs7_index == power;
                } catch (const std::exception &e) { /* pulled */
                    printf("link: %s\n", e.what());
                    return false;
                }
            }};
}
