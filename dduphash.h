/***************************************************************************
 *            dduphash.h
 *
 *  content hash for ddup: one API, multiple backends, selected at
 *  compile time by defining exactly one of:
 *
 *    -DUSE_HASH_XXHASH    libxxhash, XXH3 64-bit   (preferred)
 *    -DUSE_HASH_EVP       OpenSSL EVP, SHA-256
 *    -DUSE_HASH_GLIB      GLib GChecksum, SHA-256   (fallback, no extra deps)
 *
 *  The Makefile picks the first backend whose package is available.
 *
 *  A collision is never fatal for ddup: it only costs one extra full
 *  compare, so speed is preferred over collision resistance.
 ****************************************************************************/
#ifndef DDUPHASH_H
#define DDUPHASH_H

#include <stddef.h>
#include <stdio.h>
#include <string.h>

/*
 * dduphash_hex: hash len bytes of data, write the hex digest to out
 * (outsize bytes, must hold the digest + NUL). returns the number of hex
 * characters written, or -1 on error.
 */
static int dduphash_hex(const void *data, size_t len, char *out, size_t outsize);

/* name of the active backend, for diagnostics. */
static const char *dduphash_name(void);

#if defined(USE_HASH_XXHASH)
#include <xxhash.h>

static const char *dduphash_name(void)
{
    return "xxh3-64";
}

static int dduphash_hex(const void *data, size_t len, char *out, size_t outsize)
{
    if (outsize < 17)
        return -1;
    return sprintf(out, "%016llx", (unsigned long long)XXH3_64bits(data, len));
}

#elif defined(USE_HASH_EVP)
#include <openssl/evp.h>

static const char *dduphash_name(void)
{
    return "sha256";
}

static int dduphash_hex(const void *data, size_t len, char *out, size_t outsize)
{
    unsigned char md[EVP_MAX_MD_SIZE];
    unsigned int mdlen = 0;
    EVP_MD_CTX *ctx;
    int ok;

    if (outsize < 2 * EVP_MAX_MD_SIZE + 1)
        return -1;

    /* Avoid the one-shot EVP_Digest() signature change between OpenSSL 3 and 4. */
    ctx = EVP_MD_CTX_new();
    if (ctx == NULL)
        return -1;
    ok = EVP_DigestInit(ctx, EVP_sha256()) == 1 &&
         EVP_DigestUpdate(ctx, data, len) == 1 &&
         EVP_DigestFinal_ex(ctx, md, &mdlen) == 1;
    EVP_MD_CTX_free(ctx);
    if (!ok)
        return -1;

    for (unsigned int i = 0; i < mdlen; i++)
        sprintf(out + 2 * i, "%02x", md[i]);
    out[2 * mdlen] = '\0';
    return 2 * mdlen;
}

#elif defined(USE_HASH_GLIB)
#include <glib.h>

static const char *dduphash_name(void)
{
    return "sha256";
}

static int dduphash_hex(const void *data, size_t len, char *out, size_t outsize)
{
    char *sum;

    if (outsize < 65)
        return -1;
    sum = g_compute_checksum_for_data(G_CHECKSUM_SHA256, data, len);
    if (sum == NULL)
        return -1;
    if (strlen(sum) + 1 > outsize) {
        g_free(sum);
        return -1;
    }
    strcpy(out, sum);
    g_free(sum);
    return (int)strlen(out);
}

#else
#error "dduphash: no backend defined (-DUSE_HASH_XXHASH, -DUSE_HASH_EVP or -DUSE_HASH_GLIB)"
#endif

#endif /* DDUPHASH_H */
