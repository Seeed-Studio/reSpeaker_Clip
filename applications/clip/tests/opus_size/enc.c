/* SPDX-License-Identifier: Apache-2.0 */
#include "opus.h"
#include <stdint.h>
void emit(unsigned char *, int);
static uint64_t state[12000];
int main(void) {
    unsigned seed = 1;
    /* Match the Clip profile, including the short output buffer used during wake-up. */
    for (int complexity = 0; complexity <= 1; complexity++)
        for (int ch = 1; ch <= 2; ch++) {
            OpusEncoder *s = (void *)state;
            if (opus_encoder_get_size(ch) > sizeof(state) ||
                opus_encoder_init(s, 16000, ch, OPUS_APPLICATION_AUDIO))
                return 1;
            /* CBR requires padding that is absent from the compact build. */
            if (opus_encoder_ctl(s, OPUS_SET_VBR(0)) != (TEST_COMPACT ? OPUS_BAD_ARG : OPUS_OK))
                return 4;
            if (opus_encoder_ctl(s, OPUS_SET_BITRATE(32000 * ch)) ||
                opus_encoder_ctl(s, OPUS_SET_VBR(1)) ||
                opus_encoder_ctl(s, OPUS_SET_VBR_CONSTRAINT(0)) ||
                opus_encoder_ctl(s, OPUS_SET_COMPLEXITY(complexity)) ||
                opus_encoder_ctl(s, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE)) ||
                opus_encoder_ctl(s, OPUS_SET_LSB_DEPTH(16)) ||
                opus_encoder_ctl(s, OPUS_SET_DTX(0)) ||
                opus_encoder_ctl(s, OPUS_SET_INBAND_FEC(0)) ||
                opus_encoder_ctl(s, OPUS_SET_PACKET_LOSS_PERC(0)))
                return 2;
            for (int f = 0; f < 240; f++) {
                short pcm[640];
                unsigned char pkt[1277];
                for (int i = 0; i < 320 * ch; i++) {
                    seed = 1664525 * seed + 1013904223;
                    pcm[i] = f < 20    ? 0
                             : f < 60  ? ((i / ch) % 79 < 39 ? 9000 : -9000)
                             : f < 100 ? (i == 0 ? 32000 : 0)
                             : f < 180 ? (short)(seed >> 16)
                                       : (short)((f * 320 + i / ch) * 432);
                }
                int n = opus_encode(s, pcm, 320, pkt + 2, f < 200 ? 1275 : 80 * ch);
                if (n <= 0)
                    return 3;
                pkt[0] = n;
                pkt[1] = n >> 8;
                emit(pkt, n + 2);
            }
            /* Exercise the one-byte fallback, the other CBR padding site. */
            short silence[640] = {0};
            unsigned char toc;
            if (opus_encode(s, silence, 320, &toc, 1) != 1)
                return 5;
            emit(&toc, 1);
        }
    return 0;
}
