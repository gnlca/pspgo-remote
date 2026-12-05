#include "session.h"
#include "sfx.h"
#include "ui.h"
#include <ctype.h>
#include <pspaudio.h>
#include <pspctrl.h>
#include <pspdisplay.h>
#include <pspkernel.h>
#include <kubridge.h>
#include <pspnet_apctl.h>
#include <pspnet_resolver.h>
#include <psppower.h>
#include <pspsdk.h>
#include <psputility_netmodules.h>
#include <psputility_netparam.h>
#include <psputils.h>
#include <pspwlan.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

PSP_MODULE_INFO("NDRT LAB EXP01", PSP_MODULE_USER, 2, 2);
PSP_MAIN_THREAD_ATTR(PSP_THREAD_ATTR_USER | PSP_THREAD_ATTR_VFPU);
PSP_MAIN_THREAD_STACK_SIZE_KB(128);
PSP_HEAP_SIZE_KB(-4096);

typedef enum {
    ROUTE_AUTO = 0,
    ROUTE_TUNNEL = 1,
    ROUTE_LAN = 2,
} RouteMode;

typedef struct {
    char host[64];
    char tunnel[96];
    uint8_t key[32]; /* 256-bit PSK = 128-bit security even against Grover (post-quantum) */
    size_t key_len;
    int profile;
    int privacy;
    RouteMode mode;
} Config;

/* 32-slot lockless SPSC ring buffer (~1.48s at 11025 Hz) prevents audio drops on cellular jitter */
#define AUDIO_RING_SIZE 32
#define AUDIO_RING_MASK (AUDIO_RING_SIZE - 1)
#define AUDIO_DMA_CHUNKS 2
#define AUDIO_DMA_SAMPLES (AUDIO_SAMPLES * AUDIO_DMA_CHUNKS) /* 1024 contiguous samples = 92.8ms unbroken DMA */

/* PSP Go slide switch: bit set = slide open. Only kernel-mode callers see it (and HOLD),
   so slidebridge.prx (kernel module, loaded through ARK's kubridge) reads it for us. */
#define PSP_CTRL_SLIDE_BIT 0x20000000u
#define KERNEL_ONLY_BITS (PSP_CTRL_SLIDE_BIT | PSP_CTRL_HOLD)
unsigned int ndrtSlideButtons(void);
static int slide_bridge_ok = 0;
static int slide_seen_open = 0; /* never seen open (non-Go model or no bridge) -> slide ignored */

static void load_slide_bridge(void)
{
    char path[256];
    if (!getcwd(path, sizeof(path) - 20))
        return;
    strcat(path, "/slidebridge.prx");
    SceUID mod = kuKernelLoadModule(path, 0, NULL);
    if (mod < 0)
        mod = sceKernelLoadModule(path, 0, NULL);
    if (mod < 0)
        return;
    int status = 0;
    if (sceKernelStartModule(mod, 0, NULL, &status, NULL) < 0)
        return;
    slide_bridge_ok = 1;
}

static void peek_pad(SceCtrlData *pad)
{
    sceCtrlPeekBufferPositive(pad, 1);
    pad->Buttons &= ~PSP_CTRL_SLIDE_BIT;
    if (slide_bridge_ok) {
        unsigned int kernel_buttons = ndrtSlideButtons();
        pad->Buttons |= kernel_buttons & KERNEL_ONLY_BITS;
        if (kernel_buttons & PSP_CTRL_SLIDE_BIT)
            slide_seen_open = 1;
    }
}

static inline int is_slide_closed(unsigned int raw_pad_buttons)
{
    return slide_seen_open && !(raw_pad_buttons & PSP_CTRL_SLIDE_BIT);
}

static inline int is_device_locked(unsigned int raw_pad_buttons)
{
    return (raw_pad_buttons & PSP_CTRL_HOLD) || is_slide_closed(raw_pad_buttons);
}

/* Every render refreshes the lock from the live pad, so the lock never lingers
   while reconnecting (e.g. right after waking from slide-close standby) */
static SceUID render_sema = -1;

static void render_ui(UiState *ui)
{
    if (render_sema >= 0)
        sceKernelWaitSema(render_sema, 1, NULL);
    SceCtrlData pad;
    peek_pad(&pad);
    ui->locked = is_device_locked(pad.Buttons);
    ui->clock_ms = sceKernelGetSystemTimeLow() / 1000u;
    ui_render(ui);
    if (render_sema >= 0)
        sceKernelSignalSema(render_sema, 1);
}

/* While the main thread blocks in Wi-Fi / DNS / TLS calls, this higher-priority thread keeps
   the screen alive (~30 fps) so the SYNCING spinner actually spins. */
static UiState *volatile busy_ui = NULL;

static int busy_render_thread(SceSize size, void *args)
{
    (void)size;
    (void)args;
    for (;;) {
        UiState *ui = busy_ui;
        if (ui) {
            ui->frame++;
            render_ui(ui);
            sceDisplayWaitVblankStart();
            sceDisplayWaitVblankStart();
        } else {
            sceKernelDelayThread(20000);
        }
    }
    return 0;
}

typedef struct {
    int16_t pcm[AUDIO_SAMPLES] __attribute__((aligned(64)));
    uint8_t slices[3]; /* loudness of three ~15 ms slices -> scrolling waveform */
} AudioChunk;

static AudioChunk audio_ring[AUDIO_RING_SIZE];
static volatile uint32_t audio_head = 0;
static volatile uint32_t audio_tail = 0;
static volatile int audio_want_record = 0;
static volatile int audio_mic_ok = 0;
static volatile u64 audio_guard_until_us = 0;

/* 1st-order ~80 Hz high-pass DC-blocker removes PSP Go's sub-sonic drift at the source */
static float hp_prev_x = 0.0f;
static float hp_prev_y = 0.0f;

static void filter_mic_chunk(int16_t *pcm, int count)
{
    const float alpha = 0.955f; /* fc ~= 80 Hz @ 11025 Hz */
    float px = hp_prev_x;
    float py = hp_prev_y;
    for (int i = 0; i < count; ++i) {
        float x = (float)pcm[i];
        float y = alpha * (py + x - px);
        px = x;
        py = y;
        if (y > 32767.0f) y = 32767.0f;
        else if (y < -32767.0f) y = -32767.0f;
        pcm[i] = (int16_t)y;
    }
    hp_prev_x = px;
    hp_prev_y = py;
}

static uint8_t compute_slice_level(const int16_t *pcm, int start, int count)
{
    int64_t sum = 0;
    for (int i = 0; i < count; ++i) {
        int v = pcm[start + i];
        if (v < 0) v = -v;
        sum += v;
    }
    int avg = (int)(sum / (count > 0 ? count : 1));
    if (avg < 300)
        return 0;
    int pct = ((avg - 300) * 100) / 5500;
    if (pct > 100) pct = 100;
    return (uint8_t)pct;
}

static int audio_thread(SceSize size, void *args)
{
    (void)size;
    (void)args;
    /* Keep DMA buffer strictly separate from CPU-written filtered buffer + invalidate MIPS D-cache! */
    static int16_t dma_buf[AUDIO_DMA_SAMPLES] __attribute__((aligned(64)));
    static int16_t work_buf[AUDIO_DMA_SAMPLES] __attribute__((aligned(64)));
    int was_recording = 0;
    int dma_chunks = AUDIO_DMA_CHUNKS;

    for (;;) {
        if (!audio_want_record) {
            was_recording = 0;
            sceKernelDelayThread(8000);
            continue;
        }
        if (!audio_mic_ok) {
            if (sceAudioInputInit(0, 0x20, 0) >= 0)
                audio_mic_ok = 1;
            else {
                sceKernelDelayThread(200000);
                continue;
            }
        }
        if (!was_recording) {
            hp_prev_x = 0.0f;
            hp_prev_y = 0.0f;
            was_recording = 1;
        }
        uint32_t h = audio_head;
        if ((h - audio_tail) >= (uint32_t)(AUDIO_RING_SIZE - dma_chunks)) {
            sceKernelDelayThread(4000);
            continue;
        }
        int capture_samples = AUDIO_SAMPLES * dma_chunks;
        size_t capture_bytes = (size_t)capture_samples * sizeof(int16_t);

        /* CRITICAL on PSP MIPS: invalidate D-cache before & after hardware audio DMA so CPU never reads stale blocks */
        sceKernelDcacheWritebackInvalidateRange(dma_buf, capture_bytes);
        if (sceAudioInputBlocking(capture_samples, AUDIO_HZ, dma_buf) < 0) {
            if (dma_chunks > 1) {
                dma_chunks = 1;
                continue;
            }
            /* Never give up on the mic: flag it and let the top of the loop re-init it */
            audio_mic_ok = 0;
            dma_chunks = AUDIO_DMA_CHUNKS;
            continue;
        }
        sceKernelDcacheInvalidateRange(dma_buf, capture_bytes);

        if (!audio_want_record)
            continue;

        memcpy(work_buf, dma_buf, capture_bytes);
        /* Repair hardware (0,0) DMA-start glitch before high-pass filtering */
        if (capture_samples >= 4 && work_buf[0] == 0 && work_buf[1] == 0) {
            work_buf[0] = work_buf[2];
            work_buf[1] = work_buf[2];
        }
        filter_mic_chunk(work_buf, capture_samples);

        if ((u64)sceKernelGetSystemTimeWide() < audio_guard_until_us)
            continue;

        for (int c = 0; c < dma_chunks; ++c) {
            AudioChunk *slot = &audio_ring[(h + (uint32_t)c) & AUDIO_RING_MASK];
            const int16_t *src = &work_buf[c * AUDIO_SAMPLES];
            memcpy(slot->pcm, src, sizeof(slot->pcm));
            slot->slices[0] = compute_slice_level(slot->pcm, 0, 170);
            slot->slices[1] = compute_slice_level(slot->pcm, 170, 170);
            slot->slices[2] = compute_slice_level(slot->pcm, 340, 172);
        }
        __sync_synchronize();
        audio_head = h + (uint32_t)dma_chunks;
    }
    return 0;
}

static const char *route_mode_label(RouteMode mode)
{
    switch (mode) {
    case ROUTE_TUNNEL: return "TUNNEL";
    case ROUTE_LAN: return "LAN";
    default: return "AUTO";
    }
}

static int exit_callback(int arg1, int arg2, void *unused)
{
    (void)arg1;
    (void)arg2;
    (void)unused;
    sceKernelExitGame();
    return 0;
}

static int exit_thread(SceSize size, void *args)
{
    (void)size;
    (void)args;
    int callback = sceKernelCreateCallback("HOME", exit_callback, NULL);
    sceKernelRegisterExitCallback(callback);
    sceKernelSleepThreadCB();
    return 0;
}

static int load_config(Config *config)
{
    FILE *file = fopen("remote.cfg", "r");
    if (!file)
        return -1;
    int has_key = 0;
    char line[160];
    while (fgets(line, sizeof(line), file)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (strncmp(line, "host=", 5) == 0 && strlen(line + 5) < sizeof(config->host))
            strcpy(config->host, line + 5);
        else if (strncmp(line, "tunnel=", 7) == 0 && strlen(line + 7) < sizeof(config->tunnel))
            strcpy(config->tunnel, line + 7);
        else if (strncmp(line, "profile=", 8) == 0)
            config->profile = atoi(line + 8);
        else if (strncmp(line, "mode=", 5) == 0) {
            if (strcmp(line + 5, "tunnel") == 0) config->mode = ROUTE_TUNNEL;
            else if (strcmp(line + 5, "lan") == 0) config->mode = ROUTE_LAN;
            else config->mode = ROUTE_AUTO;
        } else if (strncmp(line, "privacy=", 8) == 0) {
            config->privacy = atoi(line + 8) != 0;
        } else if (strncmp(line, "key=", 4) == 0 && (strlen(line + 4) == 32 || strlen(line + 4) == 64)) {
            has_key = 1;
            config->key_len = strlen(line + 4) / 2;
            for (size_t i = 0; i < config->key_len; ++i) {
                char pair[] = {line[4 + i * 2], line[5 + i * 2], '\0'};
                if (!isxdigit((unsigned char)pair[0]) || !isxdigit((unsigned char)pair[1])) {
                    has_key = 0;
                    break;
                }
                config->key[i] = (uint8_t)strtol(pair, NULL, 16);
            }
        }
    }
    fclose(file);
    int has_endpoint = config->host[0] || config->tunnel[0];
    return has_key && has_endpoint && config->profile > 0 ? 0 : -1;
}

static void get_wifi_name(int profile, char *out, size_t out_len)
{
    netData data = {0};
    if (sceUtilityGetNetParam(profile, PSP_NETPARAM_NAME, &data) == 0 && data.asString[0]) {
        snprintf(out, out_len, "%.63s", data.asString);
    } else {
        snprintf(out, out_len, "Profile %d", profile);
    }
}

static const char *join_wifi(int profile, UiState *ui)
{
    if (!sceWlanGetSwitchState())
        return "Turn on WLAN switch";
    if (sceUtilityCheckNetParam(profile) != 0)
        return "Create a Wi-Fi profile";
    int state = 0;
    if (!sceNetApctlGetState(&state) && state == PSP_NET_APCTL_STATE_GOT_IP)
        return NULL;
    if (sceNetApctlConnect(profile) != 0)
        return "Wi-Fi profile failed";
    for (int i = 0; i < 250; ++i) {
        if (sceNetApctlGetState(&state) != 0)
            break;
        if (state == PSP_NET_APCTL_STATE_GOT_IP)
            return NULL;
        ui->frame++;
        render_ui(ui);
        sceKernelDelayThread(60000);
    }
    return "Wi-Fi unreachable";
}

typedef enum {
    REC_IDLE = 0,
    REC_HOLDING = 1,
    REC_LOCKED = 2,
} RecState;

#define REC_TAP_MAX_US 320000ULL
#define SFX_MIC_GUARD_US 95000ULL

static int control_mac(Session *session, UiState *ui)
{
    SceCtrlData pad;
    peek_pad(&pad);
    unsigned int ignored = pad.Buttons & ~(PSP_CTRL_HOLD | PSP_CTRL_SLIDE_BIT);
    unsigned int previous = 0;
    int precision = 0;
    int was_locked = 0;
    RecState rec_state = REC_IDLE;
    u64 rec_press_us = 0;
    uint8_t pending_slices[3] = {0, 0, 0};
    int slice_pos = 3;
    u64 last_power_tick = 0;

    audio_tail = audio_head;
    audio_want_record = 0;

    unsigned int last_tx_buttons = 0xffffffffu;
    uint8_t last_tx_flags = 0xffu;
    uint8_t last_tx_lx = 128, last_tx_ly = 128;
    int frames_since_tx = 99;

    for (;;) {
        peek_pad(&pad);
        int locked = is_device_locked(pad.Buttons);
        /* Never auto-sleep or dim while the remote runs (slide closed = lock only) */
        u64 now_us = sceKernelGetSystemTimeWide();
        if (now_us - last_power_tick >= 1000000ULL) {
            scePowerTick(PSP_POWER_TICK_ALL);
            last_power_tick = now_us;
        }

        if (locked != was_locked) {
            sfx_play(locked ? SFX_LOCK : SFX_UNLOCK);
            was_locked = locked;
            if (!locked) {
                ignored = pad.Buttons & ~(PSP_CTRL_HOLD | PSP_CTRL_SLIDE_BIT);
                previous = 0;
            }
        }

        unsigned int raw_buttons = locked ? 0u : (pad.Buttons & ~(PSP_CTRL_HOLD | PSP_CTRL_SLIDE_BIT));
        ignored &= raw_buttons;
        unsigned int buttons = raw_buttons & ~ignored;
        unsigned int pressed = buttons & ~previous;
        unsigned int released = previous & ~buttons;

        int send_cancel = 0;
        int just_finished = 0;

        if (locked) {
            if (rec_state != REC_IDLE) {
                rec_state = REC_IDLE;
                send_cancel = 1;
            }
        } else {
            /* Holding SELECT (without L/R) = precise cursor; a quick tap types Space on the Mac */
            precision = (buttons & PSP_CTRL_SELECT) && !(buttons & (PSP_CTRL_LTRIGGER | PSP_CTRL_RTRIGGER));


            if (rec_state == REC_IDLE) {
                if (pressed & PSP_CTRL_TRIANGLE) {
                    rec_state = REC_HOLDING;
                    rec_press_us = sceKernelGetSystemTimeWide();
                    audio_guard_until_us = rec_press_us + SFX_MIC_GUARD_US;
                    sfx_play(SFX_SW_OPEN);
                }
            } else if (rec_state == REC_HOLDING) {
                if (pressed & PSP_CTRL_CIRCLE) {
                    rec_state = REC_IDLE;
                    send_cancel = 1;
                    ignored |= PSP_CTRL_CIRCLE | PSP_CTRL_TRIANGLE;
                    buttons &= ~(PSP_CTRL_CIRCLE | PSP_CTRL_TRIANGLE);
                    sfx_play(SFX_SW_CANCEL);
                } else if (released & PSP_CTRL_TRIANGLE) {
                    u64 held_us = sceKernelGetSystemTimeWide() - rec_press_us;
                    if (held_us < REC_TAP_MAX_US) {
                        rec_state = REC_LOCKED;
                        sfx_play(SFX_SW_LOCK);
                    } else {
                        rec_state = REC_IDLE;
                        just_finished = 1;
                        sfx_play(SFX_SW_STOP);
                    }
                }
            } else { /* REC_LOCKED */
                if (pressed & PSP_CTRL_CIRCLE) {
                    rec_state = REC_IDLE;
                    send_cancel = 1;
                    ignored |= PSP_CTRL_CIRCLE;
                    buttons &= ~PSP_CTRL_CIRCLE;
                    sfx_play(SFX_SW_CANCEL);
                } else if (pressed & PSP_CTRL_TRIANGLE) {
                    rec_state = REC_IDLE;
                    just_finished = 1;
                    ignored |= PSP_CTRL_TRIANGLE;
                    buttons &= ~PSP_CTRL_TRIANGLE;
                    sfx_play(SFX_SW_STOP);
                }
            }
        }

        int recording = (rec_state != REC_IDLE);
        previous = buttons;

        if (recording && !audio_want_record) {
            audio_tail = audio_head;
            audio_want_record = 1;
        } else if (!recording && audio_want_record) {
            audio_want_record = 0;
            if (send_cancel) {
                audio_tail = audio_head;
                slice_pos = 3;
            }
        }

        /* Drain ready captured audio packets BEFORE sending stop so final speech isn't clipped */
        while (audio_tail != audio_head) {
            uint32_t t = audio_tail;
            __sync_synchronize();
            AudioChunk *slot = &audio_ring[t & AUDIO_RING_MASK];
            memcpy(pending_slices, slot->slices, sizeof(pending_slices));
            slice_pos = 0;
            if ((recording || just_finished) && !send_cancel &&
                send_frame(session, FRAME_AUDIO, slot->pcm, sizeof(slot->pcm)) != 0) {
                audio_want_record = 0;
                return -1;
            }
            audio_tail = t + 1;
        }
        if (!recording)
            slice_pos = 3;

        unsigned int tx_buttons = locked ? 0u : buttons;
        if (recording || send_cancel)
            tx_buttons &= ~PSP_CTRL_CIRCLE;

        uint8_t tx_lx = locked ? 128 : pad.Lx;
        uint8_t tx_ly = locked ? 128 : pad.Ly;
        uint8_t tx_flags = (uint8_t)((precision ? 0x01 : 0) |
                                     (recording ? 0x02 : 0) |
                                     (send_cancel ? 0x04 : 0));

        /* Over Cloudflare Tunnel: send immediately on any button/flag edge,
           30Hz while stick moves, 5Hz keepalive when idle or locked. */
        int should_send = 1;
        if (session->is_tunnel) {
            int stick_active = (tx_lx < 110 || tx_lx > 146 || tx_ly < 110 || tx_ly > 146);
            int stick_was_active = (last_tx_lx < 110 || last_tx_lx > 146 || last_tx_ly < 110 || last_tx_ly > 146);
            int state_changed = (tx_buttons != last_tx_buttons) || (tx_flags != last_tx_flags) ||
                                (stick_active != stick_was_active);
            frames_since_tx++;
            if (state_changed) {
                should_send = 1;
            } else if (stick_active) {
                should_send = (frames_since_tx >= 2);
            } else {
                should_send = (frames_since_tx >= 12);
            }
        }

        if (should_send) {
            uint8_t input[7];
            memcpy(input, &tx_buttons, 4);
            input[4] = tx_lx;
            input[5] = tx_ly;
            input[6] = tx_flags;
            if (send_frame(session, FRAME_INPUT, input, sizeof(input)) != 0) {
                audio_want_record = 0;
                return -1;
            }
            last_tx_buttons = tx_buttons;
            last_tx_flags = tx_flags;
            last_tx_lx = tx_lx;
            last_tx_ly = tx_ly;
            frames_since_tx = 0;
        }

        ui->buttons = locked ? 0u : (buttons | (recording ? PSP_CTRL_TRIANGLE : 0));
        ui->lx = tx_lx;
        ui->ly = tx_ly;
        ui->precision = precision;
        ui->mic_ok = audio_mic_ok;
        ui->mic_recording = recording;
        ui->locked = locked;
        if (recording && slice_pos < 3) {
            ui->mic_sample = pending_slices[slice_pos++];
            ui->mic_sample_fresh = 1;
        } else {
            ui->mic_sample_fresh = 0;
        }
        ui->frame++;
        render_ui(ui);
        sceDisplayWaitVblankStart();
    }
}

static void wait_retry(Config *config, UiState *ui, char *wifi_name, size_t wifi_len)
{
    SceCtrlData pad;
    peek_pad(&pad);
    unsigned int previous = pad.Buttons & ~(PSP_CTRL_HOLD | PSP_CTRL_SLIDE_BIT);
    for (;;) {
        int locked = is_device_locked(pad.Buttons);
        scePowerTick(PSP_POWER_TICK_ALL);
        ui->route_mode = route_mode_label(config->mode);
        ui->wifi_profile = config->profile;
        ui->endpoint = (config->mode == ROUTE_LAN && config->host[0])
                           ? config->host
                           : (config->tunnel[0] ? config->tunnel : config->host);
        ui->mic_recording = 0;
        ui->mic_sample_fresh = 0;
        ui->locked = locked;
        ui->frame++;
        render_ui(ui);
        sceDisplayWaitVblankStart();

        peek_pad(&pad);
        unsigned int cur = locked ? 0u : (pad.Buttons & ~(PSP_CTRL_HOLD | PSP_CTRL_SLIDE_BIT));
        unsigned int pressed = cur & ~previous;
        previous = cur;
        if (locked)
            continue;
        if (pressed & PSP_CTRL_CROSS) {
            sfx_play(SFX_SW_LOCK);
            return;
        }
        if (pressed & PSP_CTRL_RTRIGGER) {
            config->mode = (RouteMode)((config->mode + 1) % 3);
            sfx_play(SFX_SW_LOCK);
            continue;
        }
        int direction = (pressed & PSP_CTRL_RIGHT) ? 1 : (pressed & PSP_CTRL_LEFT) ? -1 : 0;
        if (!direction)
            continue;
        for (int n = 1; n <= 99; ++n) {
            int id = 1 + (config->profile - 1 + direction * n + 99) % 99;
            if (sceUtilityCheckNetParam(id) == 0) {
                config->profile = id;
                get_wifi_name(id, wifi_name, wifi_len);
                sfx_play(SFX_SW_LOCK);
                break;
            }
        }
    }
}

static int establish_session(const Config *config, Session *session, UiState *ui, const char **error_out)
{
    int try_lan = (config->mode == ROUTE_LAN || config->mode == ROUTE_AUTO) && config->host[0];
    int try_tunnel = (config->mode == ROUTE_TUNNEL || config->mode == ROUTE_AUTO) && config->tunnel[0];

    if (try_lan) {
        ui->active_route = "LAN";
        ui->endpoint = config->host;
        ui->status_line = "Connecting LAN...";
        render_ui(ui);
        if (connect_mac_lan(session, config->host) == 0) {
            ui->status_line = "Verifying key...";
            render_ui(ui);
            if (pair_mac(session, config->key, config->key_len) == 0)
                return 0;
            close_mac(session);
            if (!try_tunnel) {
                *error_out = "LAN pairing failed";
                return -1;
            }
        } else {
            close_mac(session);
            if (!try_tunnel) {
                *error_out = "Mac LAN unreachable";
                return -1;
            }
        }
    }

    if (try_tunnel) {
        ui->active_route = "TUNNEL";
        ui->endpoint = config->tunnel;
        ui->status_line = "Cloudflare TLS tunnel...";
        render_ui(ui);
        int trc = connect_mac_tunnel(session, config->tunnel);
        if (trc == 0) {
            ui->status_line = "Verifying key...";
            render_ui(ui);
            if (pair_mac(session, config->key, config->key_len) == 0)
                return 0;
            close_mac(session);
            *error_out = "Tunnel pairing failed";
            return -1;
        }
        close_mac(session);
        switch (trc) {
        case -1: *error_out = "Tunnel DNS failed"; break;
        case -2: *error_out = "Port 443 unreachable"; break;
        case -3: *error_out = "TLS init failed"; break;
        case -4: *error_out = "TLS 1.2 handshake failed"; break;
        case -5: *error_out = "WebSocket 101 failed"; break;
        default: *error_out = "Cloudflare tunnel offline"; break;
        }
        return -1;
    }

    *error_out = "No host configured";
    return -1;
}

int main(void)
{
    int tid = sceKernelCreateThread("Exit listener", exit_thread, 0x11, 0x1000,
                                    PSP_THREAD_ATTR_USER, NULL);
    if (tid >= 0)
        sceKernelStartThread(tid, 0, NULL);

    ui_init();
    sfx_init();
    sceCtrlSetSamplingCycle(0);
    sceCtrlSetSamplingMode(PSP_CTRL_MODE_ANALOG);
    load_slide_bridge();

    char wifi_name[64] = "Profile 1";
    UiState ui = {
        .conn = UI_CONNECTING,
        .route_mode = "AUTO",
        .active_route = "---",
        .endpoint = "---",
        .wifi_profile = 1,
        .wifi_name = wifi_name,
        .status_line = "Starting...",
        .sw_mode = "Superwhisper",
        .lx = 128,
        .ly = 128,
        .mic_ok = 1,
        .locked = 0,
    };
    render_sema = sceKernelCreateSema("render", 0, 1, 1, NULL);
    {
        int btid = sceKernelCreateThread("Busy render", busy_render_thread, 0x18, 0x4000,
                                         PSP_THREAD_ATTR_USER | PSP_THREAD_ATTR_VFPU, NULL);
        if (btid >= 0)
            sceKernelStartThread(btid, 0, NULL);
    }
    render_ui(&ui);
    sceDisplayWaitVblankStart();
    busy_ui = &ui; /* network module load can block for a while */

    Config config = {.profile = 1, .mode = ROUTE_AUTO, .privacy = 1};
    if (load_config(&config) != 0) {
        ui.conn = UI_DISCONNECTED;
        ui.privacy = 1;
        ui.status_line = "Missing remote.cfg";
        busy_ui = NULL;
        render_ui(&ui);
        sceKernelSleepThread();
        return 1;
    }

    if (sceUtilityLoadNetModule(PSP_NET_MODULE_COMMON) < 0 ||
        sceUtilityLoadNetModule(PSP_NET_MODULE_INET) < 0 ||
        pspSdkInetInit() != 0) {
        ui.conn = UI_DISCONNECTED;
        ui.status_line = "PSP network init failed";
        busy_ui = NULL;
        render_ui(&ui);
        sceKernelSleepThread();
        return 1;
    }

    /* Proven full-SNR PSP Go mic gain 0x20 (0x12 dropped voice -24dB into noise floor) */
    audio_mic_ok = (sceAudioInputInit(0, 0x20, 0) >= 0) ? 1 : 0;
    {
        /* Always run the capture thread: it re-initializes the mic by itself if init failed */
        int atid = sceKernelCreateThread("Mic capture", audio_thread, 0x24, 0x4000,
                                         PSP_THREAD_ATTR_USER, NULL);
        if (atid >= 0)
            sceKernelStartThread(atid, 0, NULL);
    }

    ui.privacy = config.privacy;
    get_wifi_name(config.profile, wifi_name, sizeof(wifi_name));

    for (;;) {
        ui.conn = UI_CONNECTING;
        ui.route_mode = route_mode_label(config.mode);
        ui.wifi_profile = config.profile;
        ui.endpoint = config.tunnel[0] ? config.tunnel : config.host;
        ui.active_route = "---";
        ui.buttons = 0;
        ui.lx = 128;
        ui.ly = 128;
        ui.mic_recording = 0;
        ui.mic_sample_fresh = 0;
        ui.status_line = "Connecting Wi-Fi...";
        busy_ui = &ui;
        render_ui(&ui);

        const char *error = join_wifi(config.profile, &ui);
        if (!error) {
            for (int attempt = 0; attempt < 3; ++attempt) {
                Session session;
                if (establish_session(&config, &session, &ui, &error) == 0) {
                    ui.conn = UI_CONNECTED;
                    ui.sw_mode = session.sw_mode;
                    ui.status_line = session.is_tunnel ? "TLS 1.2 + AES-256-GCM" : "LAN + AES-256-GCM";
                    sfx_play(SFX_CONNECT);
                    busy_ui = NULL; /* control loop renders at 60 fps itself */
                    control_mac(&session, &ui);
                    busy_ui = &ui;
                    close_mac(&session);
                    audio_want_record = 0;
                    sfx_play(SFX_DISCONNECT);
                    int ap_state = 0;
                    if (sceNetApctlGetState(&ap_state) == 0 && ap_state == PSP_NET_APCTL_STATE_GOT_IP) {
                        ui.conn = UI_CONNECTING;
                        ui.buttons = 0;
                        ui.mic_recording = 0;
                        ui.mic_sample_fresh = 0;
                        ui.status_line = "Reconnecting...";
                        render_ui(&ui);
                        sceKernelDelayThread(500000);
                        attempt = 0;
                        error = "Connection lost";
                        continue;
                    }
                    error = "Wi-Fi lost";
                    break;
                }
                close_mac(&session);
                int ap_state = 0;
                if (sceNetApctlGetState(&ap_state) != 0 || ap_state != PSP_NET_APCTL_STATE_GOT_IP)
                    break;
                if (attempt < 2) {
                    ui.status_line = "Retrying tunnel...";
                    render_ui(&ui);
                    sceKernelDelayThread(600000);
                }
            }
        }

        audio_want_record = 0;
        busy_ui = NULL;
        sceNetApctlDisconnect();
        ui.conn = UI_DISCONNECTED;
        ui.buttons = 0;
        ui.mic_recording = 0;
        ui.mic_sample_fresh = 0;
        ui.status_line = error;
        wait_retry(&config, &ui, wifi_name, sizeof(wifi_name));
    }
}
