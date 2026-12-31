/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "record.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "mabur/dvr_name.h"
#include "mabur/raw_dvr.h"

namespace {

constexpr size_t MOST_WAITING = 16 << 20;            /* bytes; about 7 s at 18 Mbit/s */
constexpr double TOO_SLOW = 5, LEAST_FREE = 200;     /* seconds, MB */

double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

struct Item {
    std::vector<uint8_t> data;
    uint32_t pts;
    double at;
};

struct Recorder {
    std::mutex mutex; /* for all that follows, up to the next comment */
    std::condition_variable wake;
    std::deque<Item> queue;
    size_t waiting = 0, most_waiting = 0;
    double busy_since = 0; /* when the picture came that is being written; 0: none is */
    bool stop = false, ended = false, done = false;
    std::string why, name;
    uint64_t pictures = 0, bytes = 0;
    double slowest = 0;
    /* only for the thread */
    std::string folder, trouble;
    double write_slowest = 0;
    mabur::DvrNamer namer;
    mabur::RawDvr dvr;
    void run();
    bool ready();
    std::unique_ptr<mabur::DvrSink> next(std::string *name);
};
Recorder *recorder; /* never freed: its thread may hang */

const char *test(const char *name) { return getenv(name); }

/* A new file, made when the first bytes come. Each second they are sent to the card itself. */
class CardFile : public mabur::DvrSink {
  public:
    CardFile(Recorder &r, std::string path) : r_(r), path_(std::move(path)) {}
    ~CardFile() override
    {
        if (fd_ >= 0)
            close(fd_);
    }
    bool write(const uint8_t *p, size_t n) override
    {
        double t = now();
        if (auto *w = test("LIVEVIDEO_SD_WAITS")) /* seconds */
            usleep(1e6 * atof(w));
        if (fd_ < 0 && (fd_ = open(path_.c_str(), O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0644)) < 0)
            return failed();
        while (n) {
            ssize_t done = ::write(fd_, p, n);
            if (done < 0 && errno == EINTR)
                continue;
            if (done <= 0)
                return failed();
            p += done, n -= done;
        }
        return took(t);
    }
    bool flush() override
    {
        double t = now();
        return fsync(fd_) ? failed() : took(t);
    }

  private:
    bool failed()
    {
        r_.trouble = strerror(errno);
        return false;
    }
    bool took(double since)
    {
        r_.write_slowest = std::max(r_.write_slowest, now() - since);
        return true;
    }
    Recorder &r_;
    std::string path_;
    int fd_ = -1;
};

std::unique_ptr<mabur::DvrSink> Recorder::next(std::string *path)
{
    *path = namer.next(folder);
    std::lock_guard<std::mutex> l(mutex);
    name = path->substr(path->rfind('/') + 1);
    return std::make_unique<CardFile>(*this, *path);
}

double free_megabytes(const std::string &folder)
{
    struct statvfs v;
    if (auto *t = test("LIVEVIDEO_SD_FREE"))
        return atof(t);
    return statvfs(folder.c_str(), &v) ? LEAST_FREE : 1e-6 * v.f_bavail * v.f_frsize;
}

/* Is there a card, with room? */
bool Recorder::ready()
{
    if (!record_has_card(folder.c_str())) {
        trouble = "no SD card";
        return false;
    }
    if (mkdir(folder.c_str(), 0755) && errno != EEXIST) {
        trouble = strerror(errno);
        return false;
    }
    if (free_megabytes(folder) < LEAST_FREE) {
        trouble = "the SD card is full";
        return false;
    }
    return true;
}

void Recorder::run()
{
#ifdef __linux__
    setpriority(PRIO_PROCESS, 0, 10); /* this thread only */
#endif
    bool ok = ready();
    if (ok) {
        std::string path;
        auto sink = next(&path);
        dvr.set_next_sink([this](std::string *p) { return next(p); });
        dvr.start(std::move(sink), 0, 0);
    }
    double looked = now();
    std::unique_lock<std::mutex> l(mutex);
    if (!ok)
        ended = true, why = trouble;
    while (!ended) {
        wake.wait(l, [this] { return stop || ended || !queue.empty(); });
        if (ended || queue.empty())
            break;
        Item item = std::move(queue.front());
        queue.pop_front();
        busy_since = item.at;
        l.unlock();
        dvr.feed(item.data.data(), item.data.size(), item.pts, true);
        bool bad = dvr.state() == mabur::RawDvr::State::Error, full = false;
        if (!bad && now() - looked > 1)
            looked = now(), full = free_megabytes(folder) < LEAST_FREE;
        l.lock();
        busy_since = 0, waiting -= item.data.size();
        pictures = dvr.samples(), bytes = dvr.bytes(), slowest = write_slowest;
        if ((bad || full) && !ended)
            ended = true, why = bad ? trouble : "the SD card is full";
    }
    ended = true;
    queue.clear();
    l.unlock();
    bool open = dvr.opened();
    uint64_t in_all = dvr.samples();
    dvr.stop();
    l.lock();
    if (open)
        pictures = in_all, bytes = std::max<uint64_t>(bytes, dvr.bytes());
    slowest = write_slowest;
    if (why.empty())
        why = trouble;
    done = true;
}

} // namespace

int record_has_card(const char *folder)
{
    struct stat card, above;
    std::string parent = folder;
    parent.erase(parent.rfind('/'));
    if (stat(parent.c_str(), &card))
        return 0;
    /* Without a card its folder would be one in the goggles' own memory */
    return getenv("LIVEVIDEO_SD") || (!stat((parent + "/..").c_str(), &above) && card.st_dev != above.st_dev);
}

void record_start(const char *folder)
{
    recorder = new Recorder;
    recorder->folder = folder;
    std::thread([] { recorder->run(); }).detach();
}

void record_picture(const picture *p)
{
    Recorder *r = recorder;
    if (!r || !p->whole)
        return;
    std::lock_guard<std::mutex> l(r->mutex);
    if (r->ended || r->stop)
        return;
    double t = now(), oldest = r->busy_since ? r->busy_since : r->queue.empty() ? t : r->queue.front().at;
    if (t - oldest > TOO_SLOW || r->waiting + p->bytes > MOST_WAITING) {
        r->ended = true, r->why = "the SD card is too slow";
        r->queue.clear();
        r->wake.notify_one();
        return;
    }
    r->queue.push_back({{p->data, p->data + p->bytes}, uint32_t(p->pts_us), t});
    r->waiting += p->bytes;
    r->most_waiting = std::max(r->most_waiting, r->waiting);
    r->wake.notify_one();
}

void record_stop(double seconds, void (*still_alive)(void))
{
    Recorder *r = recorder;
    if (!r)
        return;
    std::unique_lock<std::mutex> l(r->mutex);
    r->stop = true;
    r->wake.notify_one();
    for (double t = now(); !r->done && now() - t < seconds;) {
        l.unlock();
        still_alive();
        usleep(20000);
        l.lock();
    }
    if (!r->pictures)
        printf("no recording: %s\n", !r->why.empty() ? r->why.c_str() : r->busy_since ? "the SD card did not answer in time" : "no key picture came");
    else
        printf("recorded: %s, %llu pictures, %.1f MB; slowest write %.0f ms, at most %.1f MB waiting%s%s%s\n", r->name.c_str(), (unsigned long long)r->pictures,
               1e-6 * r->bytes, 1e3 * r->slowest, 1e-6 * r->most_waiting, r->why.empty() ? "" : "; ended early: ", r->why.c_str(),
               r->done ? "" : "; the SD card did not finish in time");
}
