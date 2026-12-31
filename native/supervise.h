/* Runs the program that has the radio and the one that has the screen, and gets both back to DJI's software whatever
 * happens to them. It opens neither itself. */
#pragma once

enum { BLIND_SECONDS = 30 }; /* at most, without a temperature to watch */

typedef struct {
    char **radio;            /* its arguments; NULL: none. Returns 3 if it could not restore the radio */
    char **picture;          /* must write a byte to the file number in $LIVEVIDEO_ALIVE at least every 3 s */
    char **restore;          /* restores the radio if the radio program did not; returns 0 if that worked. NULL: nothing to restore */
    int start_seconds;       /* allowed for getting going */
    int seconds;             /* after that, at most; 0: no limit. 30 if there is no temperature to watch */
    const char *temperature; /* folder with thermal_zone.../temp */
    const char *log;         /* DJI's log, for goggles without such a folder */
} run_plan;

int hottest(const char *folder, const char *log); /* the hottest chip in degrees, or -1; to be asked about once a second */
int supervise(const run_plan *); /* 0: ended normally and everything handed back; 1: trouble, but handed back; 2: not handed back */
