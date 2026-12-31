/* gatetest NUMBER[k][c]...: prints 1 for each picture (k: key, c: cut) that passes, else 0 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gate.h"

int main(int argc, char **argv)
{
    gate g = {0};
    for (int i = 1; i < argc; i++) {
        picture p = {.key = !!strchr(argv[i], 'k'), .whole = !strchr(argv[i], 'c'), .number = atoi(argv[i])};
        printf("%d\n", gate_pass(&g, &p));
    }
    return 0;
}
