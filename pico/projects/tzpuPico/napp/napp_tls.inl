// napp_tls.inl - HTTPS for a program: BearSSL (bearssl/, its own licence) over napp_net.inl's sockets. Included by it with
// NN_TLS defined. TLS 1.2 only, with ECDHE and ChaCha20-Poly1305 or AES-128-GCM; the server's certificate must be for the
// name asked for, in date, and lead to one of the roots in bearssl/napp_roots.h (bearssl/README.txt says how they are made).
// The program's folder needs a sources.txt (build.sh) with "bearssl/*.c".
// Copyright (c) 2026 NABU persona contributors. GNU General Public License v3.0.
#include "bearssl/bearssl.h"
#ifdef NN_ROOTS                             // A program's own list (the web browser's is long), and more ciphers.
#include NN_ROOTS
#else
#include "bearssl/napp_roots.h"
#endif

static br_ssl_client_context   tlsC NN_BIG;
static br_x509_minimal_context tlsX NN_BIG;
static uint8_t  tlsIo[BR_SSL_BUFSIZE_MONO] NN_BIG;
static uint32_t tlsAt, tlsGot, tlsTaken;    // nnBuf's records not yet given to the engine; what the last read gave.
static uint32_t tlsMs;                      // How long the last handshake took.

#ifdef NABU_HOST
#include <stdio.h>
#include <stdlib.h>
unsigned char __stdcall SystemFunction036(void *buf, unsigned long len);    // Windows' RtlGenRandom.
static bool tlsSeed(uint8_t *out, int len)
{
    return SystemFunction036(out, (unsigned long)len) != 0;
}

// The tests' own root, in place of the real ones: PICOZ80_TLSCA, a certificate (DER).
static void tlsDn(void *ctx, const void *data, size_t len)
{
    br_x509_trust_anchor *ta = ctx;
    ta->dn.data = realloc(ta->dn.data, ta->dn.len + len);
    memcpy(ta->dn.data + ta->dn.len, data, len);
    ta->dn.len += len;
}
static bool tlsTestRoot(void)
{
    static br_x509_decoder_context d;
    static br_x509_trust_anchor    ta;
    static unsigned char           der[4096];
    const char *path = getenv("PICOZ80_TLSCA");
    FILE       *f = path != NULL ? fopen(path, "rb") : NULL;
    if (f == NULL)
        return false;
    size_t n = fread(der, 1, sizeof(der), f);
    fclose(f);
    memset(&ta, 0, sizeof(ta));
    br_x509_decoder_init(&d, tlsDn, &ta);
    br_x509_decoder_push(&d, der, n);
    const br_x509_pkey *k = br_x509_decoder_get_pkey(&d);
    if (k == NULL)
        return false;
    ta.flags = BR_X509_TA_CA;
    ta.pkey  = *k;
    br_x509_minimal_init(&tlsX, &br_sha256_vtable, &ta, 1);
    return true;
}
#else
// The RP2350's random generator, with its own checks on (von Neumann, autocorrelation, CRNGT): false if it keeps failing
// them, and then there is no TLS. 192 bits each time.
static bool tlsSeed(uint8_t *out, int len)
{
#define TLS_REG(a)  (*(volatile uint32_t *)(a))
    const uint32_t trng = 0x400F0000;
    uint32_t       w[6];
    int            n = 0, bad = 0;
    TLS_REG(0x40020000 + 0x3000) = 1u << 25;                // Out of its reset (RESETS, atomic clear).
    while ((TLS_REG(0x40020008) & (1u << 25)) == 0)
        ;
    TLS_REG(trng + 0x12C) = 0;                              // Off while it is set:
    TLS_REG(trng + 0x138) = 0;                              // no check left out,
    TLS_REG(trng + 0x10C) = 3;                              // the longest ring,
    TLS_REG(trng + 0x130) = 1000;                           // and this many clocks between samples.
    TLS_REG(trng + 0x108) = 0xF;
    TLS_REG(trng + 0x12C) = 1;
    while (n < len && bad < 50)
    {
        uint32_t t0 = napp->millis(), isr;
        while (((isr = TLS_REG(trng + 0x104)) & 0xF) == 0 && napp->millis() - t0 < 200)
            ;
        if ((isr & 1) == 0)                                 // A check failed, or nothing came: again.
        {
            bad++;
            TLS_REG(trng + 0x12C) = 0;
            TLS_REG(trng + 0x108) = 0xF;
            TLS_REG(trng + 0x12C) = 1;
            continue;
        }
        for (int i = 0; i < 6; i++)
            w[i] = TLS_REG(trng + 0x114 + 4 * (uint32_t)i); // The last one read starts the next.
        TLS_REG(trng + 0x108) = 0xF;
        for (int i = 0; i < 24 && n < len; i++)
            out[n++] = ((uint8_t *)w)[i];
    }
    TLS_REG(trng + 0x12C) = 0;
    memset(w, 0, sizeof(w));
    return n == len;
#undef TLS_REG
}
#endif

static const char *tlsError(void)
{
    static char t[32];
    int         e = br_ssl_engine_last_error(&tlsC.eng);
    switch (e)
    {
        case BR_ERR_X509_NOT_TRUSTED:       return "certificate not trusted";
        case BR_ERR_X509_EXPIRED:           return "certificate out of date";
        case BR_ERR_X509_BAD_SERVER_NAME:   return "certificate of another name";
        case BR_ERR_BAD_MAC:                return "a record was changed";
        case BR_ERR_RECV_FATAL_ALERT + 70:                  // Its version, or none of the ciphers here.
        case BR_ERR_RECV_FATAL_ALERT + 40:  return "it wants TLS 1.3, or other ciphers";
        case BR_ERR_OK:                     return "closed";
    }
    snprintf(t, sizeof(t), "TLS error %d", e);
    return t;
}

// The engine and the socket moved on: 1 something was done, 0 nothing to do now, -1 the link failed, -2 closed.
static int tlsStep(void)
{
    unsigned st = br_ssl_engine_current_state(&tlsC.eng);
    size_t   len;
    if (st == BR_SSL_CLOSED)
        return -2;
    if (st & BR_SSL_SENDREC)
    {
        uint8_t *p = br_ssl_engine_sendrec_buf(&tlsC.eng, &len);
        if (len > 4096)
            len = 4096;
        if (!nnSend(0, p, (uint32_t)len, NULL))
            return -1;
        br_ssl_engine_sendrec_ack(&tlsC.eng, len);
        return 1;
    }
    if (st & BR_SSL_RECVREC)
    {
        if (tlsAt >= tlsGot)
        {
            int r = nnTake();
            tlsAt  = 0;
            tlsGot = r > 0 ? (uint32_t)r : 0;
            if (r <= 0)
                return r;
        }
        uint8_t *p = br_ssl_engine_recvrec_buf(&tlsC.eng, &len);
        if (len > tlsGot - tlsAt)
            len = tlsGot - tlsAt;
        memcpy(p, nnBuf + tlsAt, len);
        tlsAt += (uint32_t)len;
        br_ssl_engine_recvrec_ack(&tlsC.eng, len);
        return 1;
    }
    return 0;
}

// Until the engine takes data to send: the handshake, the first time.
static const char *tlsReady(uint32_t ms)
{
    uint32_t t0 = napp->millis(), keys = t0;
    while ((br_ssl_engine_current_state(&tlsC.eng) & BR_SSL_SENDAPP) == 0)
    {
        int r = tlsStep();
        if (r == -1)
            return "the link failed";
        if (r == -2)
            return br_ssl_engine_current_state(&tlsC.eng) == BR_SSL_CLOSED ? tlsError() : "cut short";
        if (napp->millis() - t0 > ms)
            return "no answer";
        if (napp->millis() - keys > 200)
        {
            keys = napp->millis();
            if (nnEsc())
                return "stopped";
        }
    }
    return NULL;
}

// On socket 0, connected: NULL, or what went wrong. now: the time, seconds since 1970 (UTC).
static const char *tlsOpen(const char *host, uint64_t now)
{
    static const uint16_t suites[] = { BR_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256, BR_TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256,
                                       BR_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256, BR_TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256,
#ifdef NN_ROOTS
                                       BR_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384, BR_TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384
#endif
                                     };
    br_ssl_engine_context *e = &tlsC.eng;
    uint8_t                seed[96];
    uint32_t               t0 = napp->millis();
    tlsAt = tlsGot = tlsTaken = 0;

    br_ssl_client_zero(&tlsC);
    br_ssl_engine_set_versions(e, BR_TLS12, BR_TLS12);
    br_ssl_engine_set_suites(e, suites, sizeof(suites) / sizeof(suites[0]));
#ifdef NABU_HOST
    if (!tlsTestRoot())
#endif
    br_x509_minimal_init(&tlsX, &br_sha256_vtable, TAs, TAs_NUM);
    br_x509_minimal_set_rsa(&tlsX, &br_rsa_i31_pkcs1_vrfy);
    br_x509_minimal_set_ecdsa(&tlsX, &br_ec_all_m31, &br_ecdsa_i31_vrfy_asn1);
    br_x509_minimal_set_hash(&tlsX, br_sha256_ID, &br_sha256_vtable);
    br_x509_minimal_set_hash(&tlsX, br_sha384_ID, &br_sha384_vtable);
    br_x509_minimal_set_hash(&tlsX, br_sha512_ID, &br_sha512_vtable);
    br_x509_minimal_set_time(&tlsX, (uint32_t)(now / 86400) + 719528, (uint32_t)(now % 86400));
    br_ssl_engine_set_x509(e, &tlsX.vtable);

    br_ssl_engine_set_rsavrfy(e, &br_rsa_i31_pkcs1_vrfy);
    br_ssl_engine_set_ec(e, &br_ec_all_m31);
    br_ssl_engine_set_ecdsa(e, &br_ecdsa_i31_vrfy_asn1);
    br_ssl_engine_set_hash(e, br_sha256_ID, &br_sha256_vtable);
    br_ssl_engine_set_hash(e, br_sha384_ID, &br_sha384_vtable);
    br_ssl_engine_set_hash(e, br_sha512_ID, &br_sha512_vtable);
    br_ssl_engine_set_prf_sha256(e, &br_tls12_sha256_prf);
#ifdef NN_ROOTS
    br_ssl_engine_set_prf_sha384(e, &br_tls12_sha384_prf);
#endif
    br_ssl_engine_set_chapol(e, &br_sslrec_in_chapol_vtable, &br_sslrec_out_chapol_vtable);
    br_ssl_engine_set_chacha20(e, &br_chacha20_ct_run);
    br_ssl_engine_set_poly1305(e, &br_poly1305_ctmul_run);
    br_ssl_engine_set_gcm(e, &br_sslrec_in_gcm_vtable, &br_sslrec_out_gcm_vtable);
    br_ssl_engine_set_aes_ctr(e, &br_aes_ct_ctr_vtable);
    br_ssl_engine_set_ghash(e, &br_ghash_ctmul);

    br_ssl_engine_set_buffer(e, tlsIo, sizeof(tlsIo), 0);
    if (!tlsSeed(seed, sizeof(seed)))
        return "no random numbers";
    br_ssl_engine_inject_entropy(e, seed, sizeof(seed));
    memset(seed, 0, sizeof(seed));
    if (!br_ssl_client_reset(&tlsC, host, 0))
        return tlsError();
    const char *err = tlsReady(15000);
    tlsMs = napp->millis() - t0;
    return err;
}

static const char *tlsWrite(const uint8_t *p, uint32_t n)
{
    if (tlsTaken != 0)                                      // The last answer's: the buffer is for both ways.
        br_ssl_engine_recvapp_ack(&tlsC.eng, tlsTaken);
    tlsTaken = 0;
    while (n > 0)
    {
        size_t      len;
        const char *err = tlsReady(8000);
        if (err != NULL)
            return err;
        uint8_t *b = br_ssl_engine_sendapp_buf(&tlsC.eng, &len);
        if (len > n)
            len = n;
        memcpy(b, p, len);
        br_ssl_engine_sendapp_ack(&tlsC.eng, len);
        p += len;
        n -= (uint32_t)len;
    }
    br_ssl_engine_flush(&tlsC.eng, 0);
    return NULL;
}

// What came, decrypted: its length and where it is (until the next call). 0 nothing yet, -1 the link failed, -2 closed.
static int tlsRead(const uint8_t **p)
{
    if (tlsTaken != 0)
        br_ssl_engine_recvapp_ack(&tlsC.eng, tlsTaken);
    tlsTaken = 0;
    for (;;)
    {
        if (br_ssl_engine_current_state(&tlsC.eng) & BR_SSL_RECVAPP)
        {
            size_t len;
            *p       = br_ssl_engine_recvapp_buf(&tlsC.eng, &len);
            tlsTaken = (uint32_t)len;
            return (int)len;
        }
        int r = tlsStep();
        if (r <= 0)
            return r;
    }
}
