#include "sfx.h"
#include <pspaudio.h>
#include <pspkernel.h>
#include <psputils.h>
#include <string.h>

#define SFX_BLOCK 512

static volatile int sfx_req_id = SFX_NONE;
static volatile uint32_t sfx_req_seq = 0;

static int sfx_thread(SceSize size, void *args)
{
    (void)size;
    (void)args;

    /* Stereo hardware channel + ping-pong double buffer so DMA never reads a buffer being written */
    int ch = sceAudioChReserve(PSP_AUDIO_NEXT_CHANNEL, SFX_BLOCK, PSP_AUDIO_FORMAT_STEREO);
    if (ch < 0)
        return 0;

    static int16_t out[2][SFX_BLOCK * 2] __attribute__((aligned(64)));
    int buf_idx = 0;
    int flush_blocks = 0;
    uint32_t seen_seq = 0;
    const int16_t *cur_data = NULL;
    int cur_len = 0;
    int cur_pos2 = 0; /* 2x oversampled cursor (22050 -> 44100 Hz) */
    const int vol = PSP_AUDIO_VOLUME_MAX / 2; /* clean non-clipping volume for PSP Go speakers */

    memset(out, 0, sizeof(out));

    for (;;) {
        uint32_t seq = sfx_req_seq;
        if (seq != seen_seq) {
            seen_seq = seq;
            int id = sfx_req_id;
            if (id > SFX_NONE && id < SFX_COUNT) {
                cur_data = SFX_CLIPS[id].data;
                cur_len = SFX_CLIPS[id].len;
                cur_pos2 = 0;
                flush_blocks = 2; /* drain DMA cleanly to silence after clip ends */
            }
        }

        if (!cur_data && flush_blocks <= 0) {
            sceKernelDelayThread(4000);
            continue;
        }

        int16_t *dst = out[buf_idx];
        buf_idx ^= 1;

        if (cur_data) {
            int total2 = cur_len * 2;
            for (int i = 0; i < SFX_BLOCK; ++i) {
                int16_t sample = 0;
                if (cur_pos2 < total2) {
                    int idx = cur_pos2 >> 1;
                    int16_t s0 = cur_data[idx];
                    if ((cur_pos2 & 1) == 0) {
                        sample = s0;
                    } else {
                        int16_t s1 = (idx + 1 < cur_len) ? cur_data[idx + 1] : 0;
                        sample = (int16_t)(((int)s0 + (int)s1) >> 1);
                    }
                    cur_pos2++;
                }
                dst[i * 2] = sample;
                dst[i * 2 + 1] = sample;
            }
            if (cur_pos2 >= total2)
                cur_data = NULL;
        } else {
            memset(dst, 0, sizeof(out[0]));
            flush_blocks--;
        }

        /* Flush MIPS D-cache to RAM before hardware audio DMA reads dst */
        sceKernelDcacheWritebackRange(dst, sizeof(out[0]));
        sceAudioOutputPannedBlocking(ch, vol, vol, dst);
    }
    return 0;
}

void sfx_init(void)
{
    int tid = sceKernelCreateThread("UI SFX", sfx_thread, 0x22, 0x2000,
                                    PSP_THREAD_ATTR_USER, NULL);
    if (tid >= 0)
        sceKernelStartThread(tid, 0, NULL);
}

void sfx_play(SfxId id)
{
    if (id <= SFX_NONE || id >= SFX_COUNT)
        return;
    sfx_req_id = (int)id;
    __sync_synchronize();
    sfx_req_seq++;
}
