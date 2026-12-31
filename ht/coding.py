"""Bit-level coding of 802.11n (HT) packets.

Bits are uint8 arrays in transmission order. Soft values are positive for 0.
"""
import zlib

import numpy as np

G0, G1 = 0o133, 0o171


def _extend(first7, n):
    """Continue a scrambler sequence (x^7 + x^4 + 1) from its first 7 bits."""
    s = list(first7)
    while len(s) < n:
        s.append(s[-7] ^ s[-4])
    return np.array(s[:n], np.uint8)


def scrambler_sequence(seed, n):
    state = [(seed >> i) & 1 for i in range(7)]  # state[i] is register x(i+1)
    first = []
    for _ in range(7):
        bit = state[6] ^ state[3]
        first.append(bit)
        state = [bit] + state[:6]
    return _extend(first, n)


def descramble(bits):
    """The first 7 SERVICE bits are sent as 0, so they show the sequence itself."""
    return bits ^ _extend(bits[:7].tolist(), len(bits))


def _branch_outputs():
    reg = np.arange(128)
    parity = np.array([bin(v).count("1") & 1 for v in range(128)], np.uint8)
    return parity[reg & G0], parity[reg & G1]


_OUT_A, _OUT_B = _branch_outputs()  # indexed by newest bit << 6 | previous 6 bits


def conv_encode(bits):
    out = np.empty(2 * len(bits), np.uint8)
    state = 0
    for i, bit in enumerate(bits):
        reg = int(bit) << 6 | state
        out[2 * i], out[2 * i + 1] = _OUT_A[reg], _OUT_B[reg]
        state = reg >> 1
    return out


def viterbi(llr):
    """Decode rate 1/2 soft values that start and end in state 0."""
    new = np.arange(64)
    prev = (new & 31)[:, None] << 1 | np.arange(2)
    reg = (new >> 5)[:, None] << 6 | prev
    sign_a, sign_b = 1.0 - 2.0 * _OUT_A[reg], 1.0 - 2.0 * _OUT_B[reg]

    pairs = np.asarray(llr, float).reshape(-1, 2)
    metric = np.full(64, -np.inf)
    metric[0] = 0.0
    choice = np.empty((len(pairs), 64), np.uint8)
    for i, (a, b) in enumerate(pairs):
        cand = metric[prev] + a * sign_a + b * sign_b
        choice[i] = cand.argmax(axis=1)
        metric = cand.max(axis=1)

    out = np.empty(len(pairs), np.uint8)
    state = 0
    for i in range(len(pairs) - 1, -1, -1):
        out[i] = state >> 5
        state = prev[state, choice[i, state]]
    return out


def crc8(bits):
    """HT-SIG checksum, most significant bit first."""
    reg = 0xFF
    for bit in bits:
        top = (reg >> 7) ^ int(bit)
        reg = (reg << 1) & 0xFF
        if top:
            reg ^= 0x07
    return np.array([(~reg >> i) & 1 for i in range(7, -1, -1)], np.uint8)


def append_fcs(frame):
    return frame + zlib.crc32(frame).to_bytes(4, "little")


def fcs_ok(frame):
    return len(frame) > 4 and append_fcs(frame[:-4]) == frame
