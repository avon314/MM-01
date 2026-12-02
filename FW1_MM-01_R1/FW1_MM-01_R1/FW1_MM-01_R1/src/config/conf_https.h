/*****************************************************************************
*                       Copyright (c)
*              Avon Building Solutions Pvt Ltd
*                   All RIGTHS RESERVED.
*
* Module Name	: conf_https.h
* Description	: Compile-time selection of the server transport (MM-01).
*				  USE_HTTPS = 1 : HTTPS (TLS 1.2, Mbed TLS 4.1.1)  - production default.
*				  USE_HTTPS = 0 : plain HTTP, original client code  - lab server only.
*				  MM_TLS_VERIFY = 1 : server certificate verified   - production default.
*				  Set USE_HTTPS=0 only through the project symbols of a lab build;
*				  production configurations must not define it.
*
* Notes			: Ported from TFW1_BMS_SERVER_R1 (feature/https-client, rev 3).
*				  Differences for MM-01:
*				  - Endpoint and token are NOT compile-time: they come from
*				    ServerCfg.server_endpoint / ServerCfg.auth_token (Utility, EEPROM).
*				    Accepted endpoint forms: see url_parse.c.
*				  - The POST interval is the application's poll timer
*				    (gb_rtc_send_to_server_f, mm_app.c), not a fixed interval here.
*				  - MM_TLS_TEST_FIXED_SEED defaults to 0. The first entropy seed is
*				    created on the device (tls_platform.c, mm_nv_seed_create_default()).
*****************************************************************************/
#ifndef CONF_HTTPS_H_
#define CONF_HTTPS_H_

#ifndef USE_HTTPS
#define USE_HTTPS		1
#endif

#if !USE_HTTPS
#warning "USE_HTTPS=0: plain-HTTP build - lab use only, do not ship"
#endif

/* TEST ONLY: use a fixed, compiled-in TLS entropy seed instead of the seed in flash.
 * Every boot then starts the RNG from the same value, so TLS keys are predictable,
 * and the seed flash block is never written.
 * For bench tests only - enable it only through the project symbols of a lab build.
 * MUST be 0 in any build that leaves the lab. */
#ifndef MM_TLS_TEST_FIXED_SEED
#define MM_TLS_TEST_FIXED_SEED	0
#endif

#if USE_HTTPS && MM_TLS_TEST_FIXED_SEED
#warning "MM_TLS_TEST_FIXED_SEED=1: fixed TLS seed - test builds only, do not ship"
#endif

/* Server authentication (tls_client.c).
 * 1 : MBEDTLS_SSL_VERIFY_REQUIRED - the server certificate must chain to a root in
 *     tls_ca_roots.h and match the configured host name, or the handshake fails.
 *     Production default.
 * 0 : MBEDTLS_SSL_VERIFY_NONE - encrypted, but ANY server (or man-in-the-middle) is
 *     accepted and receives the auth token. Lab only (e.g. a local test server with
 *     a self-signed certificate) - enable only through the project symbols of a lab
 *     build. MUST be 1 in any build that leaves the lab.
 * Certificate validity dates are NOT checked in either mode (MBEDTLS_HAVE_TIME_DATE
 * is off and time() is uptime, tls_platform.c) - see docs/https_cert_validation_report.md. */
#ifndef MM_TLS_VERIFY
#define MM_TLS_VERIFY		1
#endif

#if USE_HTTPS && !MM_TLS_VERIFY
#warning "MM_TLS_VERIFY=0: server certificate NOT verified - lab use only, do not ship"
#endif

/* Firmware constant mixed into the first (default) entropy seed, together with
 * the chip unique ID and boot-time noise (tls_platform.c). It is NOT secret: anyone
 * with the firmware image can read it. It only makes sure that two firmware
 * families never start from the same input. Generated once at random (2026-11-25). */
#define MM_TLS_DEFAULT_SEED	{ \
	0x24, 0xF1, 0x06, 0x23, 0xE0, 0x89, 0xBB, 0x1E, 0xE8, 0x29, 0xCC, 0x94, 0x6E, 0x05, 0x63, 0xA4, \
	0x23, 0x81, 0xF9, 0x5D, 0x93, 0x8A, 0x80, 0x23, 0xA2, 0x58, 0xEF, 0x9A, 0x80, 0x5C, 0xB8, 0x76 }

/* Request path used when the configured endpoint has no path
 * (same path as the existing plain-HTTP request template). */
#define HTTP_API_PATH	"/api/method/avon_iot.apis.iot.endpoint"

#endif /* CONF_HTTPS_H_ */
