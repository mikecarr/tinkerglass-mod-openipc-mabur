#include "gate.h"

int gate_pass(gate *g, const picture *p)
{
    int step = ((int)p->number - g->last_number) & 65535;
    if (g->open && step == 0) {
        g->held++;
        return 0;
    }
    if (g->open && step == 1 && p->extra && !p->whole) { /* only this one is lost */
        g->last_number = p->number;
        g->held++;
        return 0;
    }
    /* Any other step than 1: pictures are missing, or the drone restarted and counts from 0 again. */
    g->open = p->whole && (p->key || (g->open && step == 1));
    g->last_number = p->number;
    *(g->open ? &g->shown : &g->held) += 1;
    return g->open;
}
