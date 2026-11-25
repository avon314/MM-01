/*****************************************************************************
* Module Name	: tls_cfg_guard.h
* Description	: Link-time check that the app and libmbedtls41.a were built
*				  with the same Mbed TLS configuration (see tls_cfg_guard.c).
*				  Include only after the Mbed TLS config is in effect
*				  (e.g. after "mbedtls/build_info.h").
*****************************************************************************/
#ifndef TLS_CFG_GUARD_H_
#define TLS_CFG_GUARD_H_

/* The symbol name encodes the build configuration (Debug/Release), the cipher
 * profile and the configuration revision (MM_TLS_CFG_REV in mm01_mbedtls_config.h),
 * so a library built with a different configuration cannot be linked:
 *   mm_tls_cfg_guard_<debug|release>_r<REV>            ECDHE-ECDSA only (profile A)
 *   mm_tls_cfg_guard_<debug|release>_rsa_r<REV>        ECDHE-RSA only   (profile B)
 *   mm_tls_cfg_guard_<debug|release>_rsa_ecdsa_r<REV>  both suites      (2026-11-18) */
#if defined(MBEDTLS_DEBUG_C) && defined(MBEDTLS_MEMORY_DEBUG)
#define MM_TLS_CFG_DEBUG	1
#elif !defined(MBEDTLS_DEBUG_C) && !defined(MBEDTLS_MEMORY_DEBUG)
#define MM_TLS_CFG_DEBUG	0
#else
#error "Inconsistent MM-01 Mbed TLS configuration"
#endif

#ifndef MM_TLS_CFG_REV
#error "MM_TLS_CFG_REV missing from mm01_mbedtls_config.h"
#endif

#if MM_TLS_CFG_DEBUG
#define MM_TLS_CFG_BUILD	debug
#else
#define MM_TLS_CFG_BUILD	release
#endif

#if defined(MBEDTLS_KEY_EXCHANGE_ECDHE_RSA_ENABLED) && defined(MBEDTLS_KEY_EXCHANGE_ECDHE_ECDSA_ENABLED)
#define MM_TLS_CFG_PROFILE	_rsa_ecdsa
#elif defined(MBEDTLS_KEY_EXCHANGE_ECDHE_RSA_ENABLED)
#define MM_TLS_CFG_PROFILE	_rsa
#else
#define MM_TLS_CFG_PROFILE
#endif

#define MM_TLS_CFG_CAT_(b, p, r)	mm_tls_cfg_guard_##b##p##_r##r
#define MM_TLS_CFG_CAT(b, p, r)		MM_TLS_CFG_CAT_(b, p, r)
#define MM_TLS_CFG_GUARD_SYMBOL		MM_TLS_CFG_CAT(MM_TLS_CFG_BUILD, MM_TLS_CFG_PROFILE, MM_TLS_CFG_REV)

extern const int MM_TLS_CFG_GUARD_SYMBOL;

#endif /* TLS_CFG_GUARD_H_ */
