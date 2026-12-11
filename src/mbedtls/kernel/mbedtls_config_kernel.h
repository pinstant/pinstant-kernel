// mbedtls_config_kernel.h - the console kernel's mbedTLS 3.6 configuration
// (src/net/ktls.c: HTTPS for the updater, installs and recovery): a TLS 1.2 +
// TLS 1.3 *client* with certificate verification, nothing else. The same
// feature set as the SDK's runtime/mbedtls/pin/mbedtls_config_pin.h (MIT,
// same authors); mbedTLS itself is src/mbedtls (3.6.8, Apache-2.0 OR
// GPL-2.0-or-later, upstream unchanged: library/ + include/ only).
// Selected with -DMBEDTLS_CONFIG_FILE="mbedtls_config_kernel.h" (build.sh).
//
// Platform glue in src/net/ktls.c:
//   mbedtls_hardware_poll()  - entropy from rng.c (BCM2711 RNG200) only
//   mbedtls_ms_time()        - the generic timer
//   mbedtls_platform_set_time() - the kernel's wall clock (st_wall_time)
// calloc/free and gmtime_r are the kernel libc's.
// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef KERNEL_MBEDTLS_CONFIG_H
#define KERNEL_MBEDTLS_CONFIG_H

// ---- platform ----
#define MBEDTLS_PLATFORM_C
#define MBEDTLS_PLATFORM_MEMORY             // calloc/free: the kernel libc heap
#define MBEDTLS_HAVE_ASM
#define MBEDTLS_NO_UDBL_DIVISION            // no compiler-rt: no __udivti3 (bignum division only)
#define MBEDTLS_HAVE_TIME
#define MBEDTLS_HAVE_TIME_DATE              // certificate validity dates are checked
#define MBEDTLS_PLATFORM_TIME_ALT           // ... against the kernel wall clock (ktls.c)
#define MBEDTLS_PLATFORM_MS_TIME_ALT        // mbedtls_ms_time: ktls.c
#define MBEDTLS_PLATFORM_GMTIME_R_ALT      // mbedtls_platform_gmtime_r: ktls.c (libc gmtime_r)
#define MBEDTLS_NO_PLATFORM_ENTROPY         // no /dev/urandom, no OS calls
#define MBEDTLS_ENTROPY_HARDWARE_ALT        // the only source: mbedtls_hardware_poll (rng.c)
#define MBEDTLS_DEPRECATED_REMOVED

// ---- symmetric crypto (the A72 has no AES instructions: ChaCha20 is preferred) ----
#define MBEDTLS_CIPHER_C
#define MBEDTLS_AES_C
#define MBEDTLS_AES_ROM_TABLES              // const tables, no run-time generation
#define MBEDTLS_GCM_C
#define MBEDTLS_CHACHA20_C
#define MBEDTLS_POLY1305_C
#define MBEDTLS_CHACHAPOLY_C
#define MBEDTLS_MD_C
#define MBEDTLS_SHA224_C                    // required alongside SHA-256 by the PSA config
#define MBEDTLS_SHA256_C
#define MBEDTLS_SHA384_C
#define MBEDTLS_SHA512_C
#define MBEDTLS_SHA1_C                      // only so roots self-signed with SHA-1 parse (3 of Mozilla's);
                                            // SHA-1 signatures in chains are refused (default X.509 profile)
#define MBEDTLS_HKDF_C
#define MBEDTLS_CTR_DRBG_C
#define MBEDTLS_ENTROPY_C
#define MBEDTLS_CIPHER_MODE_CBC             // PSA/TLS 1.2 bookkeeping; no CBC suites are offered

// ---- public-key crypto ----
#define MBEDTLS_BIGNUM_C
#define MBEDTLS_RSA_C
#define MBEDTLS_PKCS1_V15
#define MBEDTLS_PKCS1_V21                   // RSA-PSS (TLS 1.3 CertificateVerify)
#define MBEDTLS_ECP_C
#define MBEDTLS_ECDH_C
#define MBEDTLS_ECDSA_C
#define MBEDTLS_ECP_NIST_OPTIM
#define MBEDTLS_ECP_DP_SECP256R1_ENABLED
#define MBEDTLS_ECP_DP_SECP384R1_ENABLED
#define MBEDTLS_ECP_DP_SECP521R1_ENABLED    // a few roots/intermediates are P-521
#define MBEDTLS_ECP_DP_CURVE25519_ENABLED   // X25519 key exchange (the cheapest)
#define MBEDTLS_ECP_RESTARTABLE             // TLS 1.2 ECDHE-ECDSA: the handshake's ECC in slices
#define MBEDTLS_ASN1_PARSE_C
#define MBEDTLS_ASN1_WRITE_C
#define MBEDTLS_OID_C
#define MBEDTLS_PK_C
#define MBEDTLS_PK_PARSE_C
#define MBEDTLS_BASE64_C
#define MBEDTLS_PEM_PARSE_C                 // the system trust store file is PEM

// ---- X.509 ----
#define MBEDTLS_X509_USE_C
#define MBEDTLS_X509_CRT_PARSE_C
#define MBEDTLS_X509_TRUSTED_CERTIFICATE_CALLBACK   // roots are looked up lazily by issuer
#define MBEDTLS_X509_RSASSA_PSS_SUPPORT

// ---- PSA (TLS 1.3 needs it; the TLS 1.2 code keeps the legacy APIs) ----
#define MBEDTLS_PSA_CRYPTO_C
#define MBEDTLS_PSA_KEY_STORE_DYNAMIC

// ---- TLS ----
#define MBEDTLS_SSL_TLS_C
#define MBEDTLS_SSL_CLI_C
#define MBEDTLS_SSL_PROTO_TLS1_2
#define MBEDTLS_SSL_PROTO_TLS1_3
#define MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_EPHEMERAL_ENABLED
// Session resumption (tickets, TLS 1.2 and 1.3): a repeat connection to a
// host skips the certificate chain and the server signature. TLS 1.3 only
// resumes with a fresh ECDHE (psk_dhe_ke), never plain PSK.
#define MBEDTLS_SSL_SESSION_TICKETS
#define MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_PSK_EPHEMERAL_ENABLED
#define MBEDTLS_SSL_TLS1_3_COMPATIBILITY_MODE
#define MBEDTLS_KEY_EXCHANGE_ECDHE_ECDSA_ENABLED
#define MBEDTLS_KEY_EXCHANGE_ECDHE_RSA_ENABLED
#define MBEDTLS_SSL_SERVER_NAME_INDICATION
#define MBEDTLS_SSL_ALPN
#define MBEDTLS_SSL_ENCRYPT_THEN_MAC
#define MBEDTLS_SSL_EXTENDED_MASTER_SECRET
#define MBEDTLS_SSL_KEEP_PEER_CERTIFICATE   // required by TLS 1.3
#define MBEDTLS_SSL_ALL_ALERT_MESSAGES

// Record buffers: a server may always send 16 KiB records; requests are
// written in 4 KiB records.
#define MBEDTLS_SSL_IN_CONTENT_LEN  16384
#define MBEDTLS_SSL_OUT_CONTENT_LEN 4096
#define MBEDTLS_MPI_MAX_SIZE        512     // 4096-bit RSA

#endif
