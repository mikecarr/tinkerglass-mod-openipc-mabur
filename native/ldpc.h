/* LDPC coding of 802.11n data, rate 1/2. Follows ht/ldpc.py. */
#pragma once
#include <stdint.h>

typedef struct {
    int symbols; /* OFDM symbols the data takes */
    int n;       /* codeword length */
    int words;
    int shorten, puncture, repeat; /* totals, spread evenly over the codewords */
} ldpc_plan;

void ldpc_make_tables(void); /* once, before anything else and before starting threads */
ldpc_plan ldpc_make_plan(int length, int coded_bits_per_symbol, int stbc);

/* Soft bits are positive for 0. Writes the payload, one bit a byte. Returns the rounds used by all
 * codewords; `min_rounds` forces at least that many, to time the worst case. */
int ldpc_decode(const float *soft, const ldpc_plan *p, uint8_t *bits, int min_rounds);

/* The other way: the payload, one bit a byte, to what is sent, p->symbols * coded_bits_per_symbol of them. */
void ldpc_encode(const uint8_t *bits, const ldpc_plan *p, uint8_t *sent);
