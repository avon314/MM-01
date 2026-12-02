/*****************************************************************************
*                       Copyright (c)
*              Avon Building Solutions Pvt Ltd
*                   All RIGTHS RESERVED.
*
* Module Name	: mm01_mbedtls_config.h
* Description	: Mbed TLS 4.1 TLS/X.509 configuration for MM-01.
*				  Full replacement of include/mbedtls/mbedtls_config.h, selected with
*				  -DMBEDTLS_CONFIG_FILE="mm01_mbedtls_config.h". Anything not defined
*				  here is OFF.
*
*				  Profile: TLS 1.2 client only, two cipher suites
*				  (ECDHE-ECDSA-AES128-GCM-SHA256 for ECDSA server certificates and
*				  ECDHE-RSA-AES128-GCM-SHA256 for RSA ones; RSA added 2026-11-16,
*				  both enabled 2026-11-18 so httpbin.org (RSA) and
*				  echo.free.beeceptor.com (ECDSA) both work), ECDHE on
*				  P-256. Server authenticated against built-in roots
*				  (MM_TLS_VERIFY, conf_https.h; was VERIFY_NONE until 2026-11-30).
*				  Certificates are DER only (no PEM/base64 parser is built in), and
*				  only RSA (<= 4096 bit) / ECDSA P-256 with SHA-256 can be verified:
*				  an ECDSA P-384 / SHA-384 chain (Let's Encrypt E/YE series) fails.
*
* Notes			: The app and the mbedtls41 library MUST be built with the same
*				  configuration (Debug with Debug, Release with Release), because
*				  the DEBUG-only options below change structure layouts. A mismatch
*				  is caught at link time by tls_cfg_guard.c.
*****************************************************************************/
#ifndef MM01_MBEDTLS_CONFIG_H
#define MM01_MBEDTLS_CONFIG_H

/* ---- Role and protocol ---- */
#define MBEDTLS_SSL_TLS_C
#define MBEDTLS_SSL_CLI_C
#define MBEDTLS_SSL_PROTO_TLS1_2
#define MBEDTLS_KEY_EXCHANGE_ECDHE_ECDSA_ENABLED /* ECDSA P-256 server certs (2026-11-18) */
#define MBEDTLS_KEY_EXCHANGE_ECDHE_RSA_ENABLED   /* 2026-11-16: RSA server certs (public test servers) */

/* ---- Certificates: needed to read the server's P-256 public key ---- */
#define MBEDTLS_X509_USE_C
#define MBEDTLS_X509_CRT_PARSE_C
#define MBEDTLS_X509_REMOVE_INFO

/* ---- Extensions ---- */
#define MBEDTLS_SSL_SERVER_NAME_INDICATION      /* SNI: server picks virtual host/cert */
#define MBEDTLS_SSL_EXTENDED_MASTER_SECRET      /* RFC 7627 */
#define MBEDTLS_SSL_SESSION_TICKETS             /* resumption: no ECC on later polls */
/* MBEDTLS_SSL_MAX_FRAGMENT_LENGTH removed 2026-11-19: Frappe Cloud (nginx) ignores the
 * extension, so the receive buffer must stay 16 KB anyway, and the request had to be
 * <= OUT_CONTENT_LEN, which is now 1024. */

/* ---- Record buffers (RAM) ---- */
#define MBEDTLS_SSL_IN_CONTENT_LEN              16384   /* servers send up to 16 KB records (no MFL) */
#define MBEDTLS_SSL_OUT_CONTENT_LEN             1024    /* the POST is ~350 B (max s_http_buf 1024);
                                                           tls_client_write() splits anything longer */

/* ---- Only these suites are compiled in (keep in sync with s_suites in tls_client.c) ---- */
#define MBEDTLS_SSL_CIPHERSUITES                MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256, \
                                                MBEDTLS_TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256

/* ---- Development builds only ---- */
/* MBEDTLS_SSL_KEEP_PEER_CERTIFICATE is OFF in both builds (2026-11-19): it kept a DER copy of
 * the whole server chain in the pool for the whole connection and in s_session between polls
 * (only used for the fingerprint log), and made the Debug structure layout differ from Release,
 * so Debug pool measurements did not apply to Release. */
#if defined(DEBUG)
#define MBEDTLS_DEBUG_C
#define MBEDTLS_ERROR_C
#endif

/* ---- Configuration revision: part of the link guard symbol (tls_cfg_guard.h) ----
 * Increment on every change to this file or mm01_crypto_config.h, then rebuild both libraries.
 *   1 = 2026-11-18 both suites;  2 = 2026-11-19 KEEP_PEER_CERTIFICATE off in Debug;
 *   3 = 2026-11-19 OUT_CONTENT_LEN 1024, MAX_FRAGMENT_LENGTH removed;
 *   4 = 2026-12-02 MBEDTLS_HAVE_TIME_DATE + PLATFORM_GMTIME_R_ALT (certificate dates checked) */
#define MM_TLS_CFG_REV                          4

#endif /* MM01_MBEDTLS_CONFIG_H */
