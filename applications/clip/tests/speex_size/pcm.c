/* SPDX-License-Identifier: Apache-2.0 */
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <speex/speex_preprocess.h>

void emit(unsigned char *data, int len);

/* One preprocessor at a time. Reset the arena after destruction. */
static _Alignas(8) unsigned char arena[128 * 1024];
static size_t used;

void *k_malloc(size_t bytes)
{
    size_t start = used;
    used += (bytes + 7) & ~(size_t)7;
    return used <= sizeof(arena) ? arena + start : NULL;
}

void k_free(void *ptr)
{
    (void)ptr;
}

int main(void)
{
    int levels[] = {0, 12, 40};
    uint32_t rng = 7;
    for (int j = 0; j < 3; j++) {
        SpeexPreprocessState *s = speex_preprocess_state_init(320, 16000);
        int on = 1, level = 40, decay = 30;
        if (!s || speex_preprocess_ctl(s, SPEEX_PREPROCESS_SET_NOISE_SUPPRESS, &levels[j]) ||
            speex_preprocess_ctl(s, SPEEX_PREPROCESS_SET_DEREVERB, &on) ||
            speex_preprocess_ctl(s, SPEEX_PREPROCESS_SET_DEREVERB_LEVEL, &level) ||
            speex_preprocess_ctl(s, SPEEX_PREPROCESS_SET_DEREVERB_DECAY, &decay))
            return 1;
        for (int frame = 0; frame < 300; frame++) {
            int16_t pcm[320];
            for (int i = 0; i < 320; i++) {
                rng = 1664525u * rng + 1013904223u;
                int noise = (int)(rng >> 16) - 32768;
                switch (frame / 50) {
                case 1: pcm[i] = noise / 512; break;
                case 2: pcm[i] = i == frame ? 32767 : 0; break;
                case 3: pcm[i] = noise; break;
                case 4: pcm[i] = (i % 40 - 20) * 1000 + noise / 8; break;
                default: pcm[i] = 0;
                }
            }
            int result = speex_preprocess_run(s, pcm);
            emit((unsigned char *)&result, sizeof(result));
            emit((unsigned char *)pcm, sizeof(pcm));
        }
        speex_preprocess_state_destroy(s);
        used = 0;
        memset(arena, 0, sizeof(arena));
    }
    return 0;
}
