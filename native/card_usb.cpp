/* SPDX-License-Identifier: GPL-2.0-or-later
 * card.h for an RTL8812AU, with OpenIPC's driver devourer (GPL-2.0) and libusb. The driver runs in our own program: the kernel needs none. */
#include <libusb.h>

#include <atomic>
#include <cstdio>
#include <exception>
#include <memory>

#include "RxPacket.h"
#include "SignalStop.h"
#include "UsbDeviceLock.h"
#include "UsbOpen.h"
#include "WiFiDriver.h"
#include "card.h"

static libusb_context *context;
static libusb_device_handle *handle;
static std::shared_ptr<devourer::UsbDeviceLock> usb_lock;
static std::unique_ptr<WiFiDriver> driver;
static std::unique_ptr<IRadio> radio;
static std::atomic<bool> stopping;

static SelectedChannel on(int channel) { return SelectedChannel{static_cast<uint8_t>(channel), 0, CHANNEL_WIDTH_20}; }

void card_close(void)
{
    try {
        if (radio)
            radio->Stop();
    } catch (const std::exception &) { /* pulled */
    }
    radio.reset();
    driver.reset();
    usb_lock.reset();
    if (handle) {
        libusb_release_interface(handle, 0);
        libusb_close(handle);
    }
    if (context)
        libusb_exit(context);
    handle = nullptr, context = nullptr;
}

int card_open(const char *lock_folder, int channel, char *why, int size)
{
    if (int r = libusb_init(&context)) {
        context = nullptr;
        return std::snprintf(why, size, "libusb: %s", libusb_error_name(r)), -1;
    }
    for (uint16_t id : {0x8812, 0x881a})
        if (!handle)
            handle = libusb_open_device_with_vid_pid(context, 0x0bda, id);
    if (!handle) {
        std::snprintf(why, size, "no card (RTL8812AU) found, or it cannot be opened");
        card_close();
        return 1;
    }
    try {
        auto logger = std::make_shared<Logger>();
        int r = devourer::claim_interface_reset_reopen(context, handle, logger, true, usb_lock, lock_folder);
        if (r) {
            std::snprintf(why, size, "the card cannot be used: %s", libusb_error_name(r));
        } else {
            devourer::DeviceConfig config; /* nothing in it makes the card send or answer */
            config.rx.keep_corrupted = true;
            config.usb.lock_dir = lock_folder;
            driver = std::make_unique<WiFiDriver>(logger);
            radio = driver->CreateRadio(handle, context, usb_lock, config);
            if (radio) {
                radio->InitWrite(on(channel));
                stopping = false;
                return 0;
            }
            std::snprintf(why, size, "the card's chip is not known");
        }
    } catch (const std::exception &e) {
        std::snprintf(why, size, "the card does not start: %s", e.what());
    }
    card_close();
    return -1;
}

int card_listen(void (*on_frame)(void *, const card_frame *), void *user)
{
    try {
        radio->StartRxLoop([&](const Packet &p) {
            const auto &a = p.RxAtrib;
            if (a.pkt_rpt_type != RX_PACKET_TYPE::NORMAL_RX)
                return;
            card_frame f = {p.Data.data(), static_cast<int>(p.Data.size()), a.crc_err, a.data_rate, {a.rssi[0] & 127, a.rssi[1] & 127}}; /* the top bit is something else */
            on_frame(user, &f);
        });
    } catch (const std::exception &) {
    }
    return stopping ? 0 : -1;
}

int card_tune(int channel)
{
    try {
        radio->SetMonitorChannel(on(channel));
        return 0;
    } catch (const std::exception &) {
        return -1;
    }
}

void card_stop(void)
{
    stopping = true;
    if (radio)
        radio->StopRxLoop();
}
