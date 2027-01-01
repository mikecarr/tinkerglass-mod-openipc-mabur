/* osdtest FONTS: draws the OSDs (with $REC: and REC; with $BAR: and that about the link; each | there is a new screen's) from stdin (rows, cols, then rows * cols characters of 16 bits), tells the card's number after each */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "osd.h"
#include "tg_popup.h"

int main(int argc, char **argv)
{
    int size[2];
    char path[512];
    if (argc != 2 || osd_open(argv[1]))
        return 1;
    snprintf(path, sizeof path, "%s/display/overlay", getenv("TG_RUN_ROOT"));
    while (fread(size, sizeof size, 1, stdin) == 1) {
        uint16_t *cells = malloc((size_t)size[0] * size[1] * 2);
        if (fread(cells, 2, (size_t)size[0] * size[1], stdin) != (size_t)size[0] * size[1])
            return 1;
        if (getenv("REC"))
            osd_rec(size[0], size[1], cells);
        if (getenv("BAR")) { /* \t and \n as they are */
            static char *rest;
            rest = rest ? rest : getenv("BAR");
            char *end = strchr(rest, '|');
            char text[256];
            snprintf(text, sizeof text, "%.*s", end ? (int)(end - rest) : 255, rest);
            rest = end ? end + 1 : rest;
            osd_bar(text);
        }
        int r = osd_show(size[0], size[1], cells);
        free(cells);
        tg_popup_hdr h = {0};
        FILE *f = fopen(path, "rb");
        if (f && fread(&h, sizeof h, 1, f) != 1)
            return 1;
        if (f)
            fclose(f);
        printf("%d seq=%u at %d,%d %dx%d changed %d,%d-%d,%d\n", r, h.seq, h.x, h.y, h.w, h.h, h.dx0, h.dy0, h.dx1, h.dy1);
        fflush(stdout);
    }
    if (getenv("CRASH"))
        abort();
    osd_clean();
}
