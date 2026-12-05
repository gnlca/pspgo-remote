#ifndef SESSION_H
#define SESSION_H

#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/gcm.h>
#include <mbedtls/ssl.h>
#include <stddef.h>
#include <stdint.h>

enum {
    REMOTE_PORT = 45873,
    TUNNEL_PORT = 443,
    AUDIO_SAMPLES = 512,
    AUDIO_HZ = 11025,
    FRAME_INPUT = 1,
    FRAME_AUDIO = 2
};

typedef struct {
    int socket;
    int is_tunnel;
    int tls_ready;
    uint64_t counter;
    mbedtls_gcm_context cipher;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config ssl_conf;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_entropy_context entropy;
    uint8_t ws_buf[128];
    size_t ws_pos;
    size_t ws_len;
    char sw_mode[33];
} Session;

int connect_mac_lan(Session *session, const char *host);
int connect_mac_tunnel(Session *session, const char *hostname);
int pair_mac(Session *session, const uint8_t *key, size_t key_len);
int send_frame(Session *session, uint8_t kind, const void *payload, size_t length);
void close_mac(Session *session);

#endif
