/* Puts the drone's packets together to whole pictures, with mabur-ground's own receive code. */
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const uint8_t *data; /* H.265 with start codes, valid during the callback */
    int bytes, key, whole;
    uint64_t pts_us;
    uint32_t number; /* the drone counts them to 65535 */
    int extra; /* no other picture needs this one; 0 if not known */
} picture;

typedef struct video video;

/* `config` is mabur-ground's settings file. NULL, with a message, if it cannot be used. */
video *video_new(const char *config, void (*on_picture)(void *, const picture *), void *context);
/* The flight controller's OSD, whenever a complete one has arrived: rows * cols characters, in the low 8 bits. An empty one if none came
 * for 5 s. */
void video_on_osd(video *, void (*on_osd)(void *, int rows, int cols, const uint16_t *cells), void *context);
void video_packet(video *, uint64_t us, uint16_t number, const uint8_t *body, int bytes); /* us never goes back */
void video_poll(video *, uint64_t us); /* every 20 ms, also without packets */
void video_free(video *);

#ifdef __cplusplus
}
#endif
