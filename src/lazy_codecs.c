/* libjxl and libcrypto fill large tables as they load, and an ordinary PNG capture needs neither. */
#define OPENSSL_SUPPRESS_DEPRECATED
#include "lazy.h"

#include <jxl/decode.h>
#include <jxl/encode.h>
#include <jxl/thread_parallel_runner.h>
#include <openssl/evp.h>
#include <openssl/sha.h>

typedef JxlEncoderFrameSettings settings;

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

#define THREADS(...) ROT_LAZY(ROT_SONAME_JXL_THREADS, __VA_ARGS__)
THREADS(return, void *, JxlThreadParallelRunnerCreate, (const JxlMemoryManager *mem, size_t n), (mem, n))
THREADS(, void, JxlThreadParallelRunnerDestroy, (void *runner), (runner))
THREADS(return, JxlParallelRetCode, JxlThreadParallelRunner,
    (void *runner, void *jxl, JxlParallelRunInit init, JxlParallelRunFunction run, uint32_t from, uint32_t to),
    (runner, jxl, init, run, from, to))

#define JXL(...) ROT_LAZY(ROT_SONAME_JXL, __VA_ARGS__)
JXL(return, JxlSignature, JxlSignatureCheck, (const uint8_t *data, size_t n), (data, n))
JXL(, void, JxlColorEncodingSetToSRGB, (JxlColorEncoding *colour, JXL_BOOL gray), (colour, gray))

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

JXL(return, JxlEncoder *, JxlEncoderCreate, (const JxlMemoryManager *mem), (mem))
JXL(, void, JxlEncoderDestroy, (JxlEncoder *enc), (enc))
JXL(, void, JxlEncoderInitBasicInfo, (JxlBasicInfo *info), (info))
JXL(return, JxlEncoderStatus, JxlEncoderSetBasicInfo, (JxlEncoder *enc, const JxlBasicInfo *info), (enc, info))
JXL(return, JxlEncoderStatus, JxlEncoderSetCodestreamLevel, (JxlEncoder *enc, int level), (enc, level))
JXL(return, JxlEncoderStatus, JxlEncoderSetColorEncoding, (JxlEncoder *enc, const JxlColorEncoding *c), (enc, c))
JXL(return, settings *, JxlEncoderFrameSettingsCreate, (JxlEncoder *enc, const settings *from), (enc, from))
JXL(return, JxlEncoderStatus, JxlEncoderSetFrameLossless, (settings *fs, JXL_BOOL on), (fs, on))
JXL(return, JxlEncoderStatus, JxlEncoderFrameSettingsSetOption,
    (settings *fs, JxlEncoderFrameSettingId id, int64_t value), (fs, id, value))
JXL(return, JxlEncoderStatus, JxlEncoderSetParallelRunner,
    (JxlEncoder *enc, JxlParallelRunner runner, void *data), (enc, runner, data))
JXL(return, JxlEncoderStatus, JxlEncoderSetOutputProcessor,
    (JxlEncoder *enc, struct JxlEncoderOutputProcessor out), (enc, out))
JXL(return, JxlEncoderStatus, JxlEncoderAddChunkedFrame,
    (const settings *fs, JXL_BOOL last, struct JxlChunkedFrameInputSource in), (fs, last, in))
JXL(return, JxlEncoderStatus, JxlEncoderFlushInput, (JxlEncoder *enc), (enc))
