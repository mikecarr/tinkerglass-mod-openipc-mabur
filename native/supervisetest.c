/* supervisetest SECONDS TEMPERATURE_FOLDER LOG PICTURE RADIO|- RESTORE: each a program without arguments */
#include <stdlib.h>
#include <string.h>

#include "supervise.h"

int main(int argc, char **argv)
{
    if (argc != 7)
        return 9;
    char *picture[] = {argv[4], NULL}, *radio[] = {argv[5], NULL}, *restore[] = {argv[6], NULL};
    run_plan p = {strcmp(argv[5], "-") ? radio : NULL, picture, restore, 0, atoi(argv[1]), argv[2], argv[3]};
    return supervise(&p);
}
