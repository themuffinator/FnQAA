/*
===========================================================================
FnQAA: AES-128 decryption (FIPS-197) and SHA-256 (FIPS-180-4) for fnqaa-setup.

Copyright (C) 2026 FnQAA contributors.
This file is part of FnQAA, licensed under the GNU GPL v2 or later.
===========================================================================
*/
#ifndef QAA_AES_H
#define QAA_AES_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
	uint32_t rk[44];
} qaaAes128DecKey_t;

void QAA_Aes128InitDecrypt( qaaAes128DecKey_t *ctx, const uint8_t key[16] );
void QAA_Aes128DecryptBlock( const qaaAes128DecKey_t *ctx, const uint8_t in[16], uint8_t out[16] );

/*
 * Decrypt `length` bytes in CBC mode with a zero IV (in-place safe when
 * out == in). Matches tools/xex.py: only complete 16-byte blocks are
 * decrypted; any trailing bytes (< 16) are copied unchanged.
 */
void QAA_Aes128CbcDecryptZeroIv( const uint8_t key[16], const uint8_t *in, uint8_t *out, size_t length );

typedef struct {
	uint32_t state[8];
	uint64_t bitCount;
	uint8_t buffer[64];
	size_t buffered;
} qaaSha256_t;

void QAA_Sha256Init( qaaSha256_t *ctx );
void QAA_Sha256Update( qaaSha256_t *ctx, const void *data, size_t length );
void QAA_Sha256Final( qaaSha256_t *ctx, uint8_t digest[32] );
void QAA_Sha256Hex( const uint8_t digest[32], char hex[65] );

#ifdef __cplusplus
}
#endif

#endif
