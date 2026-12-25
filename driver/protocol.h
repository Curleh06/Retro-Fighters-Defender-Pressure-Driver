/* Retro Fighters Defender (2563:0575) USB input to Windows Sixaxis reports.
 *
 * The report descriptor and layout are from DsHidMini setup-v3.28.0,
 * driver/HID/03_SXS_Col1_Joystick.h, DsHid.c and DsThirdPartyHid.c.
 * https://github.com/nefarius/DsHidMini/tree/setup-v3.28.0/driver
 *
 * BSD 3-Clause License
 *
 * Copyright (c) 2020-2026, Benjamin Höglinger-Stelzer
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 * 1. Redistributions of source code must retain the above copyright notice, this
 *    list of conditions and the following disclaimer.
 *
 * 2. Redistributions in binary form must reproduce the above copyright notice,
 *    this list of conditions and the following disclaimer in the documentation
 *    and/or other materials provided with the distribution.
 *
 * 3. Neither the name of the copyright holder nor the names of its
 *    contributors may be used to endorse or promote products derived from
 *    this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
 * DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
 * SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
 * CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
 * OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#ifndef RF_DEFENDER_PROTOCOL_H
#define RF_DEFENDER_PROTOCOL_H

#include <stddef.h>
#include <string.h>

#if defined(_MSC_VER)
#define RF_INLINE static __inline
#else
#define RF_INLINE static inline
#endif

/* All sizes below exclude the leading placeholder report ID used by the
 * Windows HID client API. Both the receiver and SXS use unnumbered reports.
 * Raw input comes from interrupt IN, NOT from a 28-byte HID ReadFile buffer. */
#define RF_RAW_SIZE      27
#define RF_INPUT_SIZE    12
#define RF_OUTPUT_SIZE   48
#define RF_FEATURE_SIZE  49
#define RF_RUMBLE_SIZE    8

typedef struct RF_REPORTS {
    unsigned char input[RF_INPUT_SIZE];
    unsigned char feature[RF_FEATURE_SIZE];
} RF_REPORTS;

static const unsigned char rf_report_descriptor[] = {
    0x05, 0x01, 0x09, 0x04, 0xA1, 0x01, 0x09, 0x01, 0xA1, 0x00,
    0x05, 0x09, 0x19, 0x01, 0x29, 0x18, 0x15, 0x00, 0x25, 0x01,
    0x35, 0x00, 0x45, 0x01, 0x75, 0x01, 0x95, 0x18, 0x81, 0x02,
    0x05, 0x01, 0x09, 0x39, 0x15, 0x00, 0x25, 0x07, 0x35, 0x00,
    0x46, 0x3B, 0x01, 0x65, 0x14, 0x75, 0x04, 0x95, 0x01, 0x81,
    0x42, 0x75, 0x01, 0x95, 0x04, 0x81, 0x03, 0x05, 0x01, 0x09,
    0x30, 0x09, 0x31, 0x09, 0x32, 0x09, 0x35, 0x09, 0x36, 0x09,
    0x36, 0x09, 0x33, 0x09, 0x34, 0x15, 0x00, 0x26, 0xFF, 0x00,
    0x35, 0x00, 0x46, 0xFF, 0x00, 0x75, 0x08, 0x95, 0x08, 0x81,
    0x02, 0x06, 0x00, 0xFF, 0x09, 0x01, 0x75, 0x08, 0x95, 0x30,
    0x91, 0x02, 0x06, 0x00, 0xFF, 0x09, 0x01, 0x15, 0x00, 0x26,
    0xFF, 0x00, 0x75, 0x08, 0x95, 0x31, 0xB1, 0x00, 0xC0, 0xC0,
};

/* Provide a valid snapshot even if SDL probes the driver before the first
 * interrupt transfer, or the wireless link has just gone away. */
RF_INLINE void rf_neutral(RF_REPORTS *out)
{
    unsigned char *f = out->feature;
    memset(out, 0, sizeof(*out));
    out->input[3] = 8;
    memset(out->input + 4, 128, 4);
    memset(out->input + 8, 255, 4);  /* SXS standard axes are inverted. */
    f[1] = 0x3F;
    memset(f + 6, 128, 4);
    f[30] = 0xEF;                    /* USB, charged. No battery telemetry. */
    /* SXS motion is little-endian. This pad does not report motion.
     * Stationary sample X=Y=gyro=512, Z=625 (one g). */
    f[42] = f[44] = f[46] = f[48] = 2;
    f[45] = 113;
}

/* The receiver seen in USB captures idles at 127,128,127,128. Keep both
 * 127 and 128 centered without compressing the endpoints or adding a dead zone. */
RF_INLINE unsigned char rf_axis(unsigned char value)
{
    return value == 127 ? 128 : value;
}

/* Convert one whole receiver packet into two views of the same instant.
 * No writes to out on error. Caller serializes publishing the pair. */
RF_INLINE int rf_convert(const unsigned char *raw, size_t len, RF_REPORTS *out)
{
    /* DS3 pressure order: Up Right Down Left L2 R2 L1 R1 Triangle Circle Cross Square. */
    static const unsigned char pressure_index[12] = { 9,7,10,8, 17,18,15,16, 11,12,13,14 };
    static const unsigned char hat_bits[9] = { 16,48,32,96,64,192,128,144,0 };
    unsigned char *f, *in;
    unsigned int face, sys, hat, i;
    if (!raw || !out || len != RF_RAW_SIZE) return 0;
    face = raw[0];
    sys = raw[1] & 0x1Fu;
    hat = raw[2] & 15u;
    if (hat > 7) hat = 8; /* Some firmware uses 15 for center. */

    rf_neutral(out);
    f = out->feature;
    in = out->input;

    /* Windows GET_FEATURE payload. HIDClass supplies the separate ID byte
     * that SDL and RPCS3 skip before interpreting these 49 bytes. */
    f[2] = (unsigned char)(hat_bits[hat] | (sys & 1) | ((sys & 12) >> 1) | ((sys & 2) << 2));
    f[3] = (unsigned char)(((face & 15) << 4) | ((face & 48) >> 2) | (face >> 6));
    f[4] = (unsigned char)(sys >> 4);
    for (i = 0; i < 4; ++i) f[6 + i] = rf_axis(raw[3 + i]);

    for (i = 0; i < 12; ++i) {
        f[14 + i] = raw[pressure_index[i]];
        /* RPCS3 gates each pressure on its corresponding digital bit.
         * A light squeeze can register before the digital threshold.
         * Preserve real amplitudes including zero, with no timed ramps. */
        if (f[14 + i]) {
            if (i < 4) f[2] |= (unsigned char)(16u << i);
            else       f[3] |= (unsigned char)(1u << (i - 4));
        }
    }

    /* Standard 12-byte joystick payload for READ_REPORT / GET_INPUT_REPORT.
     * Buttons are in a different order here than in the feature report. */
    in[0] = (unsigned char)((f[3] >> 4) | ((f[3] & 15) << 4));
    in[1] = (unsigned char)((sys & 28) | ((sys & 1) << 1) | ((sys & 2) >> 1));
    in[3] = (unsigned char)hat;
    memcpy(in + 4, f + 6, 4);
    in[8]  = (unsigned char)(255 - f[23]);  /* Circle */
    in[9]  = (unsigned char)(255 - f[24]);  /* Cross */
    in[10] = (unsigned char)(255 - f[18]);  /* L2 */
    in[11] = (unsigned char)(255 - f[19]);  /* R2 */
    return 1;
}

/* SXS command 2, after HIDClass has stripped the dummy ID. The two
 * emulators can send different lengths. Never send an unknown command or
 * relay caller-supplied bytes directly to the receiver. Caller handles
 * output timeout, lifetime, and a stop packet on clean shutdown. */
RF_INLINE int rf_rumble(const unsigned char *sxs, size_t len, unsigned char usb[RF_RUMBLE_SIZE])
{
    unsigned char small, large;
    if (!sxs || !usb || len < 8 || len > RF_OUTPUT_SIZE || sxs[0] != 2) return 0;
    small = (sxs[4] && sxs[5]) ? 255 : 0;
    large = sxs[6] ? sxs[7] : 0;
    usb[0] = 0x02;
    usb[1] = 0x08;
    usb[2] = small;
    usb[3] = large;
    usb[4] = 0xFF;
    usb[5] = usb[6] = usb[7] = 0;
    return 1;
}

#undef RF_INLINE
#endif
