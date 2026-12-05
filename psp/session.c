#include "session.h"
#include <arpa/inet.h>
#include <errno.h>
#include <mbedtls/base64.h>
#include <mbedtls/constant_time.h>
#include <mbedtls/md.h>
#include <mbedtls/platform_util.h>
#include <netinet/tcp.h>
#include <pspkernel.h>
#include <pspnet_inet.h>
#include <pspnet_resolver.h>
#include <psprtc.h>
#include <psputils.h>
#include <stdio.h>
#include <string.h>
#include <sys/select.h>

static int psp_entropy_source(void *data, unsigned char *output, size_t len, size_t *olen)
{
    (void)data;
    SceKernelUtilsMt19937Context mt;
    u64 tick = 0;
    sceRtcGetCurrentTick(&tick);
    u64 uptime = sceKernelGetSystemTimeWide();
    sceKernelUtilsMt19937Init(&mt, (u32)(tick ^ (tick >> 32) ^ uptime ^ (uptime >> 21)));
    size_t pos = 0;
    while (pos < len) {
        u32 word = sceKernelUtilsMt19937UInt(&mt) ^ (u32)sceKernelGetSystemTimeWide();
        size_t chunk = (len - pos < 4) ? (len - pos) : 4;
        memcpy(output + pos, &word, chunk);
        pos += chunk;
    }
    *olen = len;
    return 0;
}

static int resolve_host(const char *host, struct in_addr *out)
{
    if (inet_pton(AF_INET, host, out) == 1)
        return 0;
    static char resolver_buf[4096] __attribute__((aligned(64)));
    int rid = -1;
    if (sceNetResolverCreate(&rid, resolver_buf, sizeof(resolver_buf)) < 0)
        return -1;
    int rc = sceNetResolverStartNtoA(rid, host, out, 3, 3);
    sceNetResolverDelete(rid);
    return rc < 0 ? -1 : 0;
}

static int connect_tcp_timeout(struct in_addr addr, uint16_t port, int timeout_ms)
{
    struct sockaddr_in address = {
        .sin_len = sizeof(address),
        .sin_family = AF_INET,
        .sin_port = htons(port),
        .sin_addr = addr,
    };
    int sock = sceNetInetSocket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock < 0)
        return -1;

    int nonblock = 1;
    sceNetInetSetsockopt(sock, SOL_SOCKET, SO_NONBLOCK, &nonblock, sizeof(nonblock));

    int rc = sceNetInetConnect(sock, (struct sockaddr *)&address, sizeof(address));
    if (rc < 0) {
        fd_set wfds;
        FD_ZERO(&wfds);
        FD_SET(sock, &wfds);
        SceNetInetTimeval tv = {
            .tv_sec = timeout_ms / 1000,
            .tv_usec = (timeout_ms % 1000) * 1000,
        };
        int ready = sceNetInetSelect(sock + 1, NULL, &wfds, NULL, &tv);
        int err = 0;
        socklen_t errlen = sizeof(err);
        if (ready <= 0 ||
            sceNetInetGetsockopt(sock, SOL_SOCKET, SO_ERROR, &err, &errlen) < 0 ||
            err != 0) {
            sceNetInetClose(sock);
            return -1;
        }
    }

    nonblock = 0;
    sceNetInetSetsockopt(sock, SOL_SOCKET, SO_NONBLOCK, &nonblock, sizeof(nonblock));
    int enabled = 1;
    int timeout_us = 12000000;
    sceNetInetSetsockopt(sock, IPPROTO_TCP, TCP_NODELAY, &enabled, sizeof(enabled));
    sceNetInetSetsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &timeout_us, sizeof(timeout_us));
    sceNetInetSetsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &timeout_us, sizeof(timeout_us));
    return sock;
}

static int bio_send(void *ctx, const unsigned char *buf, size_t len)
{
    int sock = *(int *)ctx;
    int ret = (int)sceNetInetSend(sock, buf, len, 0);
    if (ret < 0) {
        int err = sceNetInetGetErrno();
        if (err == EAGAIN || err == EWOULDBLOCK)
            return MBEDTLS_ERR_SSL_WANT_WRITE;
        return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    }
    return ret;
}

static int bio_recv(void *ctx, unsigned char *buf, size_t len)
{
    int sock = *(int *)ctx;
    int ret = (int)sceNetInetRecv(sock, buf, len, 0);
    if (ret < 0) {
        int err = sceNetInetGetErrno();
        if (err == EAGAIN || err == EWOULDBLOCK)
            return MBEDTLS_ERR_SSL_WANT_READ;
        return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    }
    if (ret == 0)
        return MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY;
    return ret;
}

static int raw_write_all(Session *s, const uint8_t *bytes, size_t length)
{
    while (length > 0) {
        int count;
        if (s->is_tunnel) {
            count = mbedtls_ssl_write(&s->ssl, bytes, length);
            if (count == MBEDTLS_ERR_SSL_WANT_READ || count == MBEDTLS_ERR_SSL_WANT_WRITE)
                continue;
        } else {
            count = (int)sceNetInetSend(s->socket, bytes, length, 0);
        }
        if (count <= 0)
            return -1;
        bytes += count;
        length -= (size_t)count;
    }
    return 0;
}

static int raw_read_all(Session *s, uint8_t *bytes, size_t length)
{
    while (length > 0) {
        int count;
        if (s->is_tunnel) {
            count = mbedtls_ssl_read(&s->ssl, bytes, length);
            if (count == MBEDTLS_ERR_SSL_WANT_READ || count == MBEDTLS_ERR_SSL_WANT_WRITE)
                continue;
        } else {
            count = (int)sceNetInetRecv(s->socket, bytes, length, 0);
        }
        if (count <= 0)
            return -1;
        bytes += count;
        length -= (size_t)count;
    }
    return 0;
}

static int ws_handshake(Session *s, const char *hostname)
{
    uint8_t key_raw[16];
    if (mbedtls_ctr_drbg_random(&s->drbg, key_raw, sizeof(key_raw)) != 0)
        return -1;
    unsigned char key_b64[32];
    size_t key_b64_len = 0;
    if (mbedtls_base64_encode(key_b64, sizeof(key_b64), &key_b64_len, key_raw, sizeof(key_raw)) != 0)
        return -1;

    char req[384];
    int req_len = snprintf(
        req, sizeof(req),
        "GET /ws HTTP/1.1\r\n"
        "Host: %s\r\n"
        "Upgrade: websocket\r\n"
        "Connection: Upgrade\r\n"
        "Sec-WebSocket-Key: %s\r\n"
        "Sec-WebSocket-Version: 13\r\n"
        "\r\n",
        hostname, (const char *)key_b64
    );
    if (req_len <= 0 || (size_t)req_len >= sizeof(req))
        return -1;
    if (raw_write_all(s, (const uint8_t *)req, (size_t)req_len) != 0)
        return -1;

    char status[64];
    size_t slen = 0;
    int got_status = 0;
    uint8_t tail[4] = {0, 0, 0, 0};
    int found_end = 0;
    for (size_t i = 0; i < 8192; ++i) {
        uint8_t ch = 0;
        if (raw_read_all(s, &ch, 1) != 0)
            return -1;
        if (!got_status) {
            if (ch == '\r' || ch == '\n')
                got_status = 1;
            else if (slen + 1 < sizeof(status))
                status[slen++] = (char)ch;
        }
        tail[0] = tail[1];
        tail[1] = tail[2];
        tail[2] = tail[3];
        tail[3] = ch;
        if (tail[0] == '\r' && tail[1] == '\n' && tail[2] == '\r' && tail[3] == '\n') {
            found_end = 1;
            break;
        }
    }
    status[slen] = '\0';
    if (!found_end || strstr(status, " 101 ") == NULL)
        return -1;
    return 0;
}

static int ws_send_binary(Session *s, const uint8_t *payload, size_t length)
{
    uint8_t header[10];
    size_t hlen = 0;
    header[hlen++] = 0x82; /* FIN + Binary */
    if (length < 126) {
        header[hlen++] = (uint8_t)(0x80 | length);
    } else if (length <= 0xffff) {
        header[hlen++] = 0x80 | 126;
        header[hlen++] = (uint8_t)(length >> 8);
        header[hlen++] = (uint8_t)(length & 0xff);
    } else {
        return -1;
    }
    uint8_t mask[4];
    if (mbedtls_ctr_drbg_random(&s->drbg, mask, sizeof(mask)) != 0)
        return -1;
    memcpy(header + hlen, mask, 4);
    hlen += 4;

    uint8_t wire[10 + 3 + AUDIO_SAMPLES * 2 + 16];
    if (hlen + length > sizeof(wire))
        return -1;
    memcpy(wire, header, hlen);
    for (size_t i = 0; i < length; ++i)
        wire[hlen + i] = payload[i] ^ mask[i & 3];
    return raw_write_all(s, wire, hlen + length);
}

static int ws_read_exact(Session *s, uint8_t *out, size_t length)
{
    size_t got = 0;
    while (got < length) {
        if (s->ws_pos < s->ws_len) {
            size_t avail = s->ws_len - s->ws_pos;
            size_t take = (length - got < avail) ? (length - got) : avail;
            memcpy(out + got, s->ws_buf + s->ws_pos, take);
            s->ws_pos += take;
            got += take;
            continue;
        }
        uint8_t hdr[2];
        if (raw_read_all(s, hdr, 2) != 0)
            return -1;
        uint8_t opcode = hdr[0] & 0x0f;
        int masked = (hdr[1] & 0x80) != 0;
        size_t plen = hdr[1] & 0x7f;
        if (plen == 126) {
            uint8_t ext[2];
            if (raw_read_all(s, ext, 2) != 0)
                return -1;
            plen = ((size_t)ext[0] << 8) | ext[1];
        } else if (plen == 127) {
            return -1;
        }
        uint8_t mask[4] = {0};
        if (masked && raw_read_all(s, mask, 4) != 0)
            return -1;
        if (plen > sizeof(s->ws_buf))
            return -1;
        if (plen > 0 && raw_read_all(s, s->ws_buf, plen) != 0)
            return -1;
        if (masked) {
            for (size_t i = 0; i < plen; ++i)
                s->ws_buf[i] ^= mask[i & 3];
        }
        if (opcode == 0x8) /* Close */
            return -1;
        if (opcode == 0x9) { /* Ping -> reply Pong */
            uint8_t pong[2 + 4 + 125];
            uint8_t pmask[4] = {0};
            mbedtls_ctr_drbg_random(&s->drbg, pmask, 4);
            size_t n = plen <= 125 ? plen : 125;
            pong[0] = 0x8a;
            pong[1] = (uint8_t)(0x80 | n);
            memcpy(pong + 2, pmask, 4);
            for (size_t i = 0; i < n; ++i)
                pong[6 + i] = s->ws_buf[i] ^ pmask[i & 3];
            raw_write_all(s, pong, 6 + n);
            continue;
        }
        if (opcode == 0xa) /* Pong */
            continue;
        s->ws_pos = 0;
        s->ws_len = plen;
    }
    return 0;
}

static int transport_send(Session *s, const uint8_t *bytes, size_t length)
{
    return s->is_tunnel ? ws_send_binary(s, bytes, length) : raw_write_all(s, bytes, length);
}

static int transport_recv(Session *s, uint8_t *bytes, size_t length)
{
    return s->is_tunnel ? ws_read_exact(s, bytes, length) : raw_read_all(s, bytes, length);
}

static void init_session_base(Session *session, int is_tunnel)
{
    memset(session, 0, sizeof(*session));
    session->socket = -1;
    session->is_tunnel = is_tunnel;
    mbedtls_gcm_init(&session->cipher);
}

int connect_mac_lan(Session *session, const char *host)
{
    init_session_base(session, 0);
    struct in_addr addr;
    if (resolve_host(host, &addr) != 0)
        return -1;
    int sock = connect_tcp_timeout(addr, REMOTE_PORT, 1200);
    if (sock < 0)
        return -1;
    session->socket = sock;
    return 0;
}

int connect_mac_tunnel(Session *session, const char *hostname)
{
    init_session_base(session, 1);
    struct in_addr addr;
    if (resolve_host(hostname, &addr) != 0)
        return -1;
    int sock = connect_tcp_timeout(addr, TUNNEL_PORT, 5000);
    if (sock < 0)
        return -2;
    session->socket = sock;

    mbedtls_ssl_init(&session->ssl);
    mbedtls_ssl_config_init(&session->ssl_conf);
    mbedtls_ctr_drbg_init(&session->drbg);
    mbedtls_entropy_init(&session->entropy);
    session->tls_ready = 1;

    if (mbedtls_entropy_add_source(&session->entropy, psp_entropy_source, NULL, 32,
                                   MBEDTLS_ENTROPY_SOURCE_STRONG) != 0)
        return -3;

    const char *pers = "ndrt_psp_go_remote";
    if (mbedtls_ctr_drbg_seed(&session->drbg, mbedtls_entropy_func, &session->entropy,
                              (const unsigned char *)pers, strlen(pers)) != 0)
        return -3;

    if (mbedtls_ssl_config_defaults(&session->ssl_conf, MBEDTLS_SSL_IS_CLIENT,
                                    MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT) != 0)
        return -3;

    /* Outer TLS 1.2 encrypts transport; inner PG02 mutual HMAC-SHA256 + AES-256-GCM authenticates both ends. */
    mbedtls_ssl_conf_min_version(&session->ssl_conf, MBEDTLS_SSL_MAJOR_VERSION_3,
                                 MBEDTLS_SSL_MINOR_VERSION_3);
    mbedtls_ssl_conf_authmode(&session->ssl_conf, MBEDTLS_SSL_VERIFY_NONE);
    mbedtls_ssl_conf_rng(&session->ssl_conf, mbedtls_ctr_drbg_random, &session->drbg);

    if (mbedtls_ssl_setup(&session->ssl, &session->ssl_conf) != 0)
        return -3;
    if (mbedtls_ssl_set_hostname(&session->ssl, hostname) != 0)
        return -3;

    mbedtls_ssl_set_bio(&session->ssl, &session->socket, bio_send, bio_recv, NULL);

    int rc;
    while ((rc = mbedtls_ssl_handshake(&session->ssl)) != 0) {
        if (rc != MBEDTLS_ERR_SSL_WANT_READ && rc != MBEDTLS_ERR_SSL_WANT_WRITE)
            return -4;
    }

    return ws_handshake(session, hostname) == 0 ? 0 : -5;
}

static int derive(const uint8_t *key, size_t key_len, const char label[6],
                  const uint8_t nonces[32], uint8_t digest[32])
{
    uint8_t message[38];
    memcpy(message, label, 6);
    memcpy(message + 6, nonces, 32);
    return mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256),
                           key, key_len, message, sizeof(message), digest);
}

int pair_mac(Session *session, const uint8_t *key, size_t key_len)
{
    u64 rtc;
    if (sceRtcGetCurrentTick(&rtc) < 0)
        return -1;
    u64 uptime = sceKernelGetSystemTimeWide();
    uint8_t hello[20] = "PG02";
    memcpy(hello + 4, &rtc, 8);
    memcpy(hello + 12, &uptime, 8);
    uint8_t response[48], nonces[32], proof[32];
    if (transport_send(session, hello, sizeof(hello)) ||
        transport_recv(session, response, sizeof(response)))
        return -1;
    memcpy(nonces, hello + 4, 16);
    memcpy(nonces + 16, response, 16);
    if (derive(key, key_len, "server", nonces, proof) || mbedtls_ct_memcmp(proof, response + 16, 32))
        return -1;
    if (derive(key, key_len, "client", nonces, proof) || transport_send(session, proof, sizeof(proof)))
        return -1;
    uint8_t ok[34];
    if (transport_recv(session, ok, sizeof(ok)) || memcmp(ok, "OK", 2) ||
        derive(key, key_len, "stream", nonces, proof))
        return -1;
    memcpy(session->sw_mode, ok + 2, 32);
    session->sw_mode[32] = '\0';
    if (!session->sw_mode[0])
        strcpy(session->sw_mode, "Superwhisper");
    int result = mbedtls_gcm_setkey(&session->cipher, MBEDTLS_CIPHER_ID_AES, proof, 256);
    mbedtls_platform_zeroize(proof, sizeof(proof));
    return result;
}

int send_frame(Session *session, uint8_t kind, const void *payload, size_t length)
{
    uint8_t frame[3 + AUDIO_SAMPLES * 2 + 16], nonce[12] = {0};
    if (length > AUDIO_SAMPLES * 2 || session->counter == UINT64_MAX)
        return -1;
    frame[0] = kind;
    frame[1] = (uint8_t)(length & 0xff);
    frame[2] = (uint8_t)(length >> 8);
    uint64_t counter = session->counter++;
    for (int i = 11; i >= 4; --i) {
        nonce[i] = (uint8_t)(counter & 0xff);
        counter >>= 8;
    }
    if (mbedtls_gcm_crypt_and_tag(&session->cipher, MBEDTLS_GCM_ENCRYPT, length,
                                  nonce, sizeof(nonce), frame, 3, payload, frame + 3,
                                  16, frame + 3 + length))
        return -1;
    return transport_send(session, frame, 3 + length + 16);
}

void close_mac(Session *session)
{
    if (session->tls_ready) {
        mbedtls_ssl_close_notify(&session->ssl);
        mbedtls_ssl_free(&session->ssl);
        mbedtls_ssl_config_free(&session->ssl_conf);
        mbedtls_ctr_drbg_free(&session->drbg);
        mbedtls_entropy_free(&session->entropy);
        session->tls_ready = 0;
    }
    if (session->socket >= 0) {
        sceNetInetClose(session->socket);
        session->socket = -1;
    }
    mbedtls_gcm_free(&session->cipher);
}
