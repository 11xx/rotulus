/* libjxl and libcrypto fill large tables as they load, and an ordinary PNG capture needs neither. */
#define OPENSSL_SUPPRESS_DEPRECATED
#include "lazy.h"

#include <jxl/decode.h>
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

#define JXL(...) ROT_LAZY(ROT_SONAME_JXL, __VA_ARGS__)
JXL(return, JxlSignature, JxlSignatureCheck, (const uint8_t *data, size_t n), (data, n))
JXL(return, JxlDecoder *, JxlDecoderCreate, (const JxlMemoryManager *mem), (mem))
JXL(, void, JxlDecoderDestroy, (JxlDecoder *dec), (dec))
JXL(return, JxlDecoderStatus, JxlDecoderSubscribeEvents, (JxlDecoder *dec, int events), (dec, events))
JXL(return, JxlDecoderStatus, JxlDecoderSetUnpremultiplyAlpha, (JxlDecoder *dec, JXL_BOOL on), (dec, on))
JXL(return, JxlDecoderStatus, JxlDecoderSetInput, (JxlDecoder *dec, const uint8_t *data, size_t n), (dec, data, n))
JXL(return, size_t, JxlDecoderReleaseInput, (JxlDecoder *dec), (dec))
JXL(, void, JxlDecoderCloseInput, (JxlDecoder *dec), (dec))
JXL(return, JxlDecoderStatus, JxlDecoderProcessInput, (JxlDecoder *dec), (dec))
JXL(return, JxlDecoderStatus, JxlDecoderGetBasicInfo, (const JxlDecoder *dec, JxlBasicInfo *info), (dec, info))
JXL(return, JxlDecoderStatus, JxlDecoderSetImageOutCallback,
    (JxlDecoder *dec, const JxlPixelFormat *format, JxlImageOutCallback row, void *data), (dec, format, row, data))
