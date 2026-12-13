#ifndef COGITOR_MBEDTLS_CONFIG_H
#define COGITOR_MBEDTLS_CONFIG_H

//------------------------------------------------------------------------------
// Minimal mbedTLS 3.6 configuration for the Cogitor IoT Platform:
//   - CoAPS: DTLS 1.2 client, PSK, AES-128-CCM-8 (udp :5684) - always built;
//   - MQTTS: TLS 1.2 client, ECDHE-ECDSA, AES-128-GCM, server certificate
//     verified against the platform CA (tcp :8883) - only when MQTT_SUPPORT.
// Everything else is compiled out to fit the STM32F407 (512 KiB flash,
// 128 KiB SRAM). Crypto is the legacy (non-PSA) path, so no PSA key store or
// storage is linked.
//
// Entropy comes from the STM32 hardware RNG (see mbedtls_port.cpp); there is
// no platform entropy source, no RTC and no file system. Certificate validity
// dates are therefore not checked; the chain signature and the host name are.
//------------------------------------------------------------------------------

// Platform: a static buffer serves every mbedtls_calloc (no heap on this MCU).
#define MBEDTLS_PLATFORM_C
#define MBEDTLS_PLATFORM_MEMORY
#define MBEDTLS_MEMORY_BUFFER_ALLOC_C
#define MBEDTLS_MEMORY_ALIGN_MULTIPLE 8

// Entropy: hardware poll only, DRBG on top.
#define MBEDTLS_NO_PLATFORM_ENTROPY
#define MBEDTLS_ENTROPY_HARDWARE_ALT
#define MBEDTLS_ENTROPY_C
#define MBEDTLS_ENTROPY_MAX_SOURCES 2
#define MBEDTLS_CTR_DRBG_C

// Symmetric primitives and hashes used by the PSK suite and the PRF.
#define MBEDTLS_AES_C
#define MBEDTLS_AES_ROM_TABLES
#define MBEDTLS_CCM_C
#define MBEDTLS_CIPHER_C
#define MBEDTLS_MD_C
#define MBEDTLS_SHA256_C
#define MBEDTLS_CONSTANT_TIME_C

#if MQTT_SUPPORT
// Server-certificate verification (MQTTS): X.509 chain built on EC P-256.
#define MBEDTLS_GCM_C
#define MBEDTLS_ASN1_PARSE_C
#define MBEDTLS_ASN1_WRITE_C
#define MBEDTLS_BASE64_C
#define MBEDTLS_BIGNUM_C
#define MBEDTLS_OID_C
#define MBEDTLS_PK_C
#define MBEDTLS_PK_PARSE_C
#define MBEDTLS_PEM_PARSE_C
#define MBEDTLS_X509_USE_C
#define MBEDTLS_X509_CRT_PARSE_C
#define MBEDTLS_ECP_C
#define MBEDTLS_ECP_DP_SECP256R1_ENABLED
#define MBEDTLS_ECDSA_C
#define MBEDTLS_ECDH_C
#endif

// TLS / DTLS 1.2 client: PSK for CoAPS, ECDHE-ECDSA for MQTTS.
#define MBEDTLS_SSL_TLS_C
#define MBEDTLS_SSL_CLI_C
#define MBEDTLS_SSL_PROTO_TLS1_2
#define MBEDTLS_SSL_PROTO_DTLS
#define MBEDTLS_SSL_DTLS_ANTI_REPLAY
#define MBEDTLS_KEY_EXCHANGE_PSK_ENABLED
#if MQTT_SUPPORT
#define MBEDTLS_SSL_SERVER_NAME_INDICATION
#define MBEDTLS_KEY_EXCHANGE_ECDHE_ECDSA_ENABLED
#define MBEDTLS_SSL_CIPHERSUITES \
    MBEDTLS_TLS_PSK_WITH_AES_128_CCM_8, \
    MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256
#else
#define MBEDTLS_SSL_CIPHERSUITES MBEDTLS_TLS_PSK_WITH_AES_128_CCM_8
#endif
#define MBEDTLS_PSK_MAX_LEN 64          // platform PSK is the 64-char SHA-256 hex string

// Record sizes: one CoAP message per DTLS record. 1 KiB is ample for the
// platform's JSON payloads and keeps the handshake/record buffers small.
#define MBEDTLS_SSL_IN_CONTENT_LEN  1024
#define MBEDTLS_SSL_OUT_CONTENT_LEN 1024

// Not used on this firmware: no RSA, no client certificates, no CRL/CSR, no
// clock, no sockets, no debug. PSA, TLS 1.3, sessions, tickets and cookies are
// left undefined. Timers are supplied by the DTLS port (timer callbacks).

#endif // COGITOR_MBEDTLS_CONFIG_H
