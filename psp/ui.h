#ifndef UI_H
#define UI_H

#include <stdint.h>

typedef enum {
    UI_CONNECTING = 0,
    UI_CONNECTED = 1,
    UI_DISCONNECTED = 2,
} UiConnState;

typedef struct {
    UiConnState conn;
    const char *route_mode;
    const char *active_route;
    const char *endpoint;
    int wifi_profile;
    const char *wifi_name;
    const char *status_line;
    const char *sw_mode;
    unsigned int buttons;
    uint8_t lx;
    uint8_t ly;
    int precision;
    int mic_ok;
    int mic_recording;
    uint8_t mic_sample;
    int mic_sample_fresh;
    int locked;
    unsigned int clock_ms; /* wall clock for time-based animation (spinner) */
    int privacy; /* mask endpoint with asterisks (screen recording safe) */
    uint32_t frame;
} UiState;

void ui_init(void);
void ui_render(const UiState *state);

#endif
