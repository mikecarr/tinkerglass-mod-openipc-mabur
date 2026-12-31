"""LDPC coding of 802.11n data, rate 1/2.

A packet's bits are spread over codewords whose known zeros are not sent (shortening), whose
last parity bits may be dropped (puncturing) or whose first bits may be sent again (repetition).
"""
from dataclasses import dataclass

import numpy as np

from ht.ldpc_tables import RATE_1_2

KNOWN_ZERO = 1e3  # soft value of a shortened bit, relative to the strongest received one
ITERATIONS = 40
SCALE = 0.75  # min-sum overestimates; this makes up for most of it


@dataclass
class Plan:
    symbols: int  # OFDM symbols the data takes
    n: int  # codeword length
    shorten: list[int]  # per codeword, as the next two
    puncture: list[int]
    repeat: list[int]


def plan(length, coded_bits_per_symbol, stbc):
    """How `length` bytes are laid out (IEEE 802.11, "LDPC PPDU encoding process")."""
    payload = 16 + 8 * length
    step = coded_bits_per_symbol * (2 if stbc else 1)
    available = step * -(-2 * payload // step)

    if available <= 648:
        words, n = 1, 1296 if available >= payload + 456 else 648
    elif available <= 1296:
        words, n = 1, 1944 if available >= payload + 732 else 1296
    elif available <= 1944:
        words, n = 1, 1944
    elif available <= 2592:
        words, n = 2, 1944 if available >= payload + 1458 else 1296
    else:
        words, n = -(-payload // 972), 1944

    parity = words * n // 2
    shorten = max(0, parity - payload)
    puncture = max(0, words * n - available - shorten)
    if (10 * puncture > parity and 5 * shorten < 6 * puncture) or 10 * puncture > 3 * parity:
        available += step
        puncture = max(0, words * n - available - shorten)
    repeat = max(0, available - parity - payload)

    def spread(total):
        return [total // words + (i < total % words) for i in range(words)]

    return Plan(available // coded_bits_per_symbol, n, spread(shorten), spread(puncture), spread(repeat))


def encode(bits, p):
    base, z, k = RATE_1_2[p.n], p.n // 24, p.n // 2
    out, at = [], 0
    for shorten, puncture, repeat in zip(p.shorten, p.puncture, p.repeat):
        info = np.zeros(k, np.uint8)
        info[:k - shorten] = bits[at:at + k - shorten]
        at += k - shorten
        blocks = info.reshape(12, z)
        sums = np.zeros((12, z), np.uint8)
        for r, row in enumerate(base):
            for block, shift in zip(blocks, row):
                if shift >= 0:
                    sums[r] ^= np.roll(block, -shift)
        # The parity part is a staircase after its first block, whose terms cancel in the sum of all rows.
        first = np.bitwise_xor.reduce(sums)
        parity = [first]
        previous = np.zeros(z, np.uint8)
        for r in range(11):
            shift = base[r][12]
            previous = previous ^ sums[r] ^ (np.roll(first, -shift) if shift >= 0 else 0)
            parity.append(previous)
        sent = np.concatenate([info[:k - shorten], np.concatenate(parity)[:k - puncture]])
        out += [sent, np.resize(sent, repeat)]
    return np.concatenate(out)


def _checks(n):
    """For each row of the base matrix: the bits taking part, (blocks, z)."""
    z = n // 24
    return [np.array([c * z + (np.arange(z) + s) % z for c, s in enumerate(row) if s >= 0])
            for row in RATE_1_2[n]]


_CHECKS = {n: _checks(n) for n in RATE_1_2}


def _min_sum(soft, n):
    """Layered min-sum over all codewords (rows of `soft`) at once; returns bits and success."""
    checks = _CHECKS[n]
    total = soft.copy()
    messages = [np.zeros((len(soft),) + c.shape) for c in checks]
    for _ in range(ITERATIONS):
        for r, c in enumerate(checks):
            extrinsic = total[:, c] - messages[r]
            size = np.abs(extrinsic)
            order = np.argsort(size, axis=1)
            low = np.take_along_axis(size, order[:, :2], axis=1)
            smallest = np.where(np.arange(len(c))[None, :, None] == order[:, :1], low[:, 1:], low[:, :1])
            sign = np.where(extrinsic < 0, -1.0, 1.0)
            messages[r] = SCALE * smallest * sign * sign.prod(axis=1, keepdims=True)
            total[:, c] = extrinsic + messages[r]
        bits = total < 0
        if not any(np.bitwise_xor.reduce(bits[:, c], axis=1).any() for c in checks):
            return bits, True
    return bits, False


def decode(soft, p):
    """The payload bits, and whether every parity check holds."""
    k = p.n // 2
    known_zero = KNOWN_ZERO * np.abs(soft).max()
    words = np.zeros((len(p.shorten), p.n))
    at = 0
    for word, shorten, puncture, repeat in zip(words, p.shorten, p.puncture, p.repeat):
        info, parity = k - shorten, k - puncture
        sent = np.array(soft[at:at + info + parity], float)
        at += info + parity
        np.add.at(sent, np.arange(repeat) % len(sent), soft[at:at + repeat])
        at += repeat
        word[:info] = sent[:info]
        word[info:k] = known_zero
        word[k:k + parity] = sent[info:]
    bits, ok = _min_sum(words, p.n)
    return np.concatenate([b[:k - s] for b, s in zip(bits, p.shorten)]).astype(np.uint8), ok
