/* libcrypto fills large tables as it loads, and an ordinary capture does not need it. */
#define OPENSSL_SUPPRESS_DEPRECATED
#include "lazy.h"

#include <openssl/evp.h>
#include <openssl/sha.h>

/* clang-format off */
#define CRYPTO(...) ROT_LAZY(ROT_SONAME_CRYPTO, __VA_ARGS__)
CRYPTO(return, EVP_MD_CTX *, EVP_MD_CTX_new, (void), ())
CRYPTO(, void, EVP_MD_CTX_free, (EVP_MD_CTX *ctx), (ctx))
CRYPTO(return, const EVP_MD *, EVP_sha256, (void), ())
CRYPTO(return, int, EVP_DigestInit_ex, (EVP_MD_CTX *ctx, const EVP_MD *md, ENGINE *impl), (ctx, md, impl))
CRYPTO(return, int, EVP_DigestUpdate, (EVP_MD_CTX *ctx, const void *data, size_t n), (ctx, data, n))
CRYPTO(return, int, EVP_DigestFinal_ex, (EVP_MD_CTX *ctx, unsigned char *md, unsigned int *n), (ctx, md, n))
CRYPTO(return, int, SHA256_Init, (SHA256_CTX *ctx), (ctx))
CRYPTO(return, int, SHA256_Update, (SHA256_CTX *ctx, const void *data, size_t n), (ctx, data, n))
CRYPTO(return, int, SHA256_Final, (unsigned char *md, SHA256_CTX *ctx), (md, ctx))
CRYPTO(return, unsigned char *, SHA256, (const unsigned char *data, size_t n, unsigned char *md), (data, n, md))
