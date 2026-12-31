# Test recordings

`openofdm_mcs0.dat` and `openofdm_mcs1.dat` are real 802.11n packets from a TP-Link WDR3500,
recorded over a cable with a USRP N210. 20 MS/s, interleaved little-endian int16 I/Q.

Source: https://github.com/jhshi/openofdm, `testing_inputs/conducted/`, files
`dot11n_6.5mbps_98_5f_d3_c7_06_27_e8_de_27_90_6e_42.dat` and
`dot11n_13mbps_98_5f_d3_c7_06_27_e8_de_27_90_6e_42.dat`, renamed and otherwise unchanged.
Apache-2.0, see `LICENSE-openofdm`.

# LDPC reference results

`ldpc_radiolab.json` holds random payloads with their coding plan and coded bits (rate 1/2), as produced by
the separate encoder in https://github.com/rockyco/RadioLab (Apache-2.0),
`radiolab/models/wifi/fixtures_references_wifi_tx_tx_coding.py`. Bits are hex with a leading 1 as a marker.
