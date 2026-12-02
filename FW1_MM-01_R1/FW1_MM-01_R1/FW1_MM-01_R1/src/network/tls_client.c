/*****************************************************************************
*                       Copyright (c)
*              Avon Building Solutions Pvt Ltd
*                   All RIGTHS RESERVED.
*
* Module Name	: tls_client.c
* Description	: TLS 1.2 client for the server POST, on Mbed TLS 4.1 over the
*				  lwIP netconn API.
*				  Profile: ECDHE-ECDSA- and ECDHE-RSA-AES128-GCM-SHA256,
*				  ECDHE on P-256, 16 KB receive / 1 KB send buffer (no max fragment
*				  length request), session tickets for resumption.
*				  Server authentication (MM_TLS_VERIFY = 1, conf_https.h):
*				  MBEDTLS_SSL_VERIFY_REQUIRED against the roots in tls_ca_roots.h
*				  (ISRG Root X1 + Root YR) and the configured host name (SAN/CN).
*				  Certificate dates are checked against the DS1339A RTC (UTC,
*				  tls_platform.c). A failure caused ONLY by dates allows one
*				  "time recovery" connection that sends "NT":1 so the server's CT
*				  reply can correct the RTC (verify_cb below).
*				  See docs/https_cert_validation_report.md.
*
* Notes			: Single connection, used only from Send_Data_Client_To_Server.
*				  All Mbed TLS memory comes from a dedicated static pool.
*				  Ported from TFW1_BMS_SERVER_R1 (feature/https-client, rev 3).
*				  MM-01 changes: default seed created on the device when none
*				  exists (no UART provisioning); watchdog restarted before each
*				  blocking step of the connect.
*****************************************************************************/
#include "conf_https.h"

#if USE_HTTPS

#include <string.h>
#include "asf.h"
#include "FreeRTOS.h"
#include "task.h"
#include "lwip/api.h"
#include "psa/crypto.h"
#include "mbedtls/build_info.h"
#include "mbedtls/ssl.h"
#include "mbedtls/platform.h"
#include "mbedtls/memory_buffer_alloc.h"
#include "mbedtls/x509_crt.h"
#include "user_uart.h"
#include "tls_client.h"
#include "tls_platform.h"
#include "tls_cfg_guard.h"
#include "newlib_lock.h"			/* MM_MEM_STATS */

#define TLS_POOL_SIZE			(40960u)	/* 16 KB receive buffer + RSA chain/verify (2026-11-16) */
#define TLS_READ_TIMEOUT_MS		(5000u)

static unsigned char		s_pool[TLS_POOL_SIZE];
static mbedtls_ssl_config	s_conf;
static mbedtls_ssl_context	s_ssl;
static mbedtls_ssl_session	s_session;			/* kept between polls */
static int					s_have_session;
static int					s_ssl_active;		/* s_ssl initialised */
static int					s_handshake_done;
static int					s_ready;			/* tls_platform_init() done */
#if MM_TLS_VERIFY
#include "tls_ca_roots.h"
static mbedtls_x509_crt		s_ca;				/* trusted roots; DER stays in flash (nocopy) */

/* Certificate-date time recovery (see verify_cb):
 * armed  - a date-only failure may be relaxed once. Set at boot, by an RTC update from
 *          SNTP or the Utility (tls_client_date_recovery_rearm), and by a full handshake
 *          whose dates passed. NOT set by the server's CT reply.
 * active - the current connection was accepted only because dates were relaxed.
 * verified - certificate verification ran on this connection (not a resumed session). */
#define DATE_FLAGS	(MBEDTLS_X509_BADCERT_EXPIRED | MBEDTLS_X509_BADCERT_FUTURE)
static uint8_t				s_date_recovery_armed = 1u;
static uint8_t				s_date_recovery_active;
static uint8_t				s_verify_ran;
#endif

static struct
{
	struct netconn	*conn;
	struct netbuf	*nb;						/* partly consumed receive buffer */
	u16_t			off;
	portTickType	t_connect;					/* tick of TCP connect (diagnostics) */
} s_io;

/* ECDSA first (smaller, faster certificates); RSA for servers with RSA certificates. */
static const int		s_suites[] = { MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256,
									   MBEDTLS_TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256, 0 };
static const uint16_t	s_groups[] = { MBEDTLS_SSL_IANA_TLS_GROUP_SECP256R1,
									   MBEDTLS_SSL_IANA_TLS_GROUP_NONE };

#if defined(MBEDTLS_DEBUG_C)
#include "mbedtls/debug.h"

/* Mbed TLS debug level for Debug builds: 1 = errors, 2 = handshake steps,
 * 3 = negotiated values (cipher suite, curve, extensions). Hex dumps are filtered out.
 * TFW1: default 1 (MM-01: 3). At 9600 baud the level-3 trace makes a full handshake
 * take 10-20 s, longer than public servers allow; set MM_TLS_DEBUG_LEVEL=3 in the
 * project symbols only for a step-by-step trace against a local test server. */
#ifndef MM_TLS_DEBUG_LEVEL
#define MM_TLS_DEBUG_LEVEL		1
#endif

static int is_hex_dump_line(const char *s)
{
	/* Mbed TLS dump lines look like "0000:  16 03 03 ..." or "dumping 'xxx' (n bytes)".
	 * With this newlib printf (no %zx support) the offset prints as "000zx:", so
	 * those lines are matched here too - otherwise the hex dumps slow the handshake
	 * at 9600 baud past the server's handshake timeout. */
	int i;

	if ((strncmp(s, "dumping", 7) == 0) || (strncmp(s, "000zx:", 6) == 0))
	{
		return 1;
	}
	for (i = 0; i < 4; i++)
	{
		char c = s[i];
		if (!(((c >= '0') && (c <= '9')) || ((c >= 'a') && (c <= 'f'))))
		{
			return 0;
		}
	}
	return s[4] == ':';
}

static void tls_debug(void *ctx, int level, const char *file, int line, const char *str)
{
	const char *base = file;
	const char *p;

	(void)ctx;
	(void)level;
	if (is_hex_dump_line(str))
	{
		return;
	}
	for (p = file; *p != '\0'; p++)
	{
		if ((*p == '/') || (*p == '\\'))
		{
			base = p + 1;
		}
	}
	Print_Message("\nTLSDBG ");
	Print_Message(base);
	Print_Message(":");
	Print_Number(line);
	Print_Message(" ");
	Print_Message(str);				/* str ends with '\n' */
}
#endif

static void print_err(const char *what, int ret)
{
	unsigned int code = (unsigned int)(-ret);

	Print_Message("\nTLS: ");
	Print_Message(what);
	Print_Message(" failed, -0x");
	Print_ASCII_HEX((int)((code >> 8) & 0xFFu));
	Print_ASCII_HEX((int)(code & 0xFFu));
}

#if MM_TLS_VERIFY
/* Certificate verification result flags (MBEDTLS_X509_BADCERT_*, x509.h), printed in
 * hex because MBEDTLS_X509_REMOVE_INFO removes mbedtls_x509_crt_verify_info():
 *   0x00000004 CN_MISMATCH  host name not in the certificate (wrong endpoint or MITM)
 *   0x00000008 NOT_TRUSTED  chain does not end at a root in tls_ca_roots.h (MITM, or
 *                           the server changed CA - see the report, scenario 3)
 *   0x00000001 EXPIRED      certificate past its notAfter date (RTC time, UTC)
 *   0x00000200 FUTURE       certificate before its notBefore date (RTC wrong or not set)
 *   0x00004000 BAD_MD / 0x00008000 BAD_PK / 0x00010000 BAD_KEY
 *                           algorithm or key size not accepted by the profile */
static void print_verify_flags(void)
{
	uint32_t flags = mbedtls_ssl_get_verify_result(&s_ssl);

	Print_Message("\nTLS: server certificate rejected, flags 0x");
	Print_ASCII_HEX((int)((flags >> 24) & 0xFFu));
	Print_ASCII_HEX((int)((flags >> 16) & 0xFFu));
	Print_ASCII_HEX((int)((flags >> 8) & 0xFFu));
	Print_ASCII_HEX((int)(flags & 0xFFu));
}

/* Parses the roots of tls_ca_roots.h into s_ca. Returns the number loaded.
 * One bad root does not disable the others; zero roots is fatal (fail closed). */
static int load_trusted_roots(void)
{
	int n = 0;
	int ret;

	mbedtls_x509_crt_init(&s_ca);
	if ((ret = mbedtls_x509_crt_parse_der_nocopy(&s_ca, s_root_isrg_x1, sizeof(s_root_isrg_x1))) == 0)
	{
		n++;
	}
	else
	{
		print_err("root ISRG X1 parse", ret);
	}
	if ((ret = mbedtls_x509_crt_parse_der_nocopy(&s_ca, s_root_isrg_yr, sizeof(s_root_isrg_yr))) == 0)
	{
		n++;
	}
	else
	{
		print_err("root YR parse", ret);
	}
	return n;
}

/* Mbed TLS calls this once per certificate of the chain (root first, leaf last) with
 * that certificate's own flags. A certificate whose ONLY problem is its date (EXPIRED
 * and/or FUTURE) is let through while recovery is armed, so the device can send "NT"
 * and get the server time (CT). Chain, signature and host-name failures are never
 * relaxed. Recovery is consumed only by a successful handshake (tls_client_connect). */
static int verify_cb(void *ctx, mbedtls_x509_crt *crt, int depth, uint32_t *flags)
{
	(void)ctx;
	(void)crt;
	(void)depth;

	s_verify_ran = 1u;
	if (((*flags & DATE_FLAGS) != 0u) && ((*flags & ~(uint32_t)DATE_FLAGS) == 0u) &&
	    (s_date_recovery_armed != 0u))
	{
		*flags &= ~(uint32_t)DATE_FLAGS;
		s_date_recovery_active = 1u;
	}
	return 0;
}

int tls_client_date_recovery_active(void)
{
	return (int)s_date_recovery_active;
}

void tls_client_date_recovery_rearm(void)
{
	s_date_recovery_armed = 1u;
}
#endif

/* ---------------------------------------------------------------------------
 * BIO callbacks: Mbed TLS <-> lwIP netconn
 * ------------------------------------------------------------------------- */
static int bio_send(void *ctx, const unsigned char *buf, size_t len)
{
	err_t err;

	(void)ctx;
	err = netconn_write(s_io.conn, buf, len, NETCONN_COPY);
	if (err != ERR_OK)
	{
		void *pending = NULL;

		/* lwIP 1.4.1: -1 ERR_MEM, -3 ERR_TIMEOUT, -10 ERR_ABRT, -11 ERR_RST (peer reset), -12 ERR_CLSD */
		Print_Message("\nTLS: netconn_write err = -");
		Print_Number((int)(-err));
		Print_Message(", ms since TCP connect = ");
		Print_Number((int)((xTaskGetTickCount() - s_io.t_connect) * portTICK_RATE_MS));

		/* Diagnostics: show what the server sent before the reset, if anything is still
		 * queued (netconn_recv refuses to read after a fatal error, so peek the mailbox).
		 * A TLS alert record starts 15 03 03 00 02 <level> <description>. */
		if ((s_io.conn != NULL) && sys_mbox_valid(&s_io.conn->recvmbox) &&
			(sys_arch_mbox_tryfetch(&s_io.conn->recvmbox, &pending) != SYS_MBOX_EMPTY) &&
			(pending != NULL))
		{
			struct pbuf *p = (struct pbuf *)pending;
			unsigned char b[8];
			u16_t n = pbuf_copy_partial(p, b, sizeof(b), 0);
			u16_t i;

			Print_Message("\nTLS: server sent before reset (len ");
			Print_Number((int)p->tot_len);
			Print_Message("): ");
			for (i = 0; i < n; i++)
			{
				Print_ASCII_HEX((int)b[i]);
				Print_Message(" ");
			}
			pbuf_free(p);
		}
		else
		{
			Print_Message("\nTLS: nothing received from the server before the reset");
		}
		return TLS_ERR_NET;
	}
	return (int)len;
}

static int bio_recv_timeout(void *ctx, unsigned char *buf, size_t len, uint32_t timeout_ms)
{
	u16_t avail;
	u16_t n;
	(void)ctx;

	if (s_io.nb == NULL)
	{
		err_t err;

		netconn_set_recvtimeout(s_io.conn, (int)timeout_ms);	/* 0 = block in both APIs */
		err = netconn_recv(s_io.conn, &s_io.nb);
		if (err == ERR_TIMEOUT)
		{
			s_io.nb = NULL;
			return MBEDTLS_ERR_SSL_TIMEOUT;
		}
		if (err == ERR_CLSD)
		{
			s_io.nb = NULL;
			return 0;									/* peer closed: EOF */
		}
		if (err != ERR_OK)
		{
			s_io.nb = NULL;
			return TLS_ERR_NET;
		}
		s_io.off = 0;
	}

	avail = (u16_t)(netbuf_len(s_io.nb) - s_io.off);
	n = (len < avail) ? (u16_t)len : avail;
	netbuf_copy_partial(s_io.nb, buf, n, s_io.off);
	s_io.off = (u16_t)(s_io.off + n);

	if (s_io.off >= netbuf_len(s_io.nb))
	{
		netbuf_delete(s_io.nb);
		s_io.nb = NULL;
	}
	return (int)n;
}

/* ---------------------------------------------------------------------------
 * One-time initialisation (retried every poll until a seed exists)
 * ------------------------------------------------------------------------- */
#if defined(MBEDTLS_DEBUG_C)
/* ---------------------------------------------------------------------------
 * Debug builds: one-shot check of the PSA primitives used by the ECDHE client
 * key exchange (diagnosis of -0x7F80 MBEDTLS_ERR_SSL_HW_ACCEL_FAILED, which
 * hides the PSA status). Prints "PSA <step> = <status>", 0 = PSA_SUCCESS.
 * ------------------------------------------------------------------------- */
static void print_status(const char *what, psa_status_t st)
{
	Print_Message("\nPSA ");
	Print_Message(what);
	Print_Message(" = ");
	if (st < 0)
	{
		Print_Message("-");
		Print_Number((int)(-st));
	}
	else
	{
		Print_Number((int)st);
	}
}

static void psa_selftest(void)
{
	psa_key_attributes_t attr = psa_key_attributes_init();
	mbedtls_svc_key_id_t ka = MBEDTLS_SVC_KEY_ID_INIT;
	mbedtls_svc_key_id_t kb = MBEDTLS_SVC_KEY_ID_INIT;
	uint8_t buf[65];
	uint8_t secret[32];
	size_t len = 0;
	size_t slen = 0;
	psa_status_t st;

	Print_Message("\nPSA self-test (ECDHE P-256):");
	st = psa_generate_random(buf, 32);
	print_status("generate_random", st);

	psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_DERIVE);
	psa_set_key_algorithm(&attr, PSA_ALG_ECDH);
	psa_set_key_type(&attr, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
	psa_set_key_bits(&attr, 256);

	st = psa_generate_key(&attr, &ka);
	print_status("generate_key A", st);
	st = psa_generate_key(&attr, &kb);
	print_status("generate_key B", st);
	st = psa_export_public_key(kb, buf, sizeof(buf), &len);
	print_status("export_public_key B", st);
	Print_Message(" len ");
	Print_Number((int)len);
	st = psa_raw_key_agreement(PSA_ALG_ECDH, ka, buf, len, secret, sizeof(secret), &slen);
	print_status("raw_key_agreement", st);
	Print_Message(" len ");
	Print_Number((int)slen);

	(void)psa_destroy_key(ka);
	(void)psa_destroy_key(kb);
	tls_pool_stats_print();
}
#endif

int tls_platform_init(void)
{
	if (MM_TLS_CFG_GUARD_SYMBOL != 1)		/* real reference: link error if app/library configs differ */
	{
		return TLS_ERR_INIT;
	}
	if (s_ready)
	{
		return 0;
	}
	if (!mm_nv_seed_present())
	{
		/* First use on this device (or the seed block was lost): create the
		 * default seed (tls_platform.c). If the flash write fails, HTTPS stays
		 * off for this poll and this is retried at the next one. */
		if (mm_nv_seed_create_default() != 0)
		{
			Print_Message("\nTLS: default seed could not be written - HTTPS off for this poll");
			return TLS_ERR_NO_SEED;
		}
		Print_Message("\nTLS: default seed created");
	}

	mbedtls_memory_buffer_alloc_init(s_pool, sizeof(s_pool));
	mbedtls_platform_set_nv_seed(mm_nv_seed_read, mm_nv_seed_write);

	if (psa_crypto_init() != PSA_SUCCESS)
	{
		Print_Message("\nTLS: psa_crypto_init failed");
		return TLS_ERR_INIT;
	}
#if defined(MBEDTLS_DEBUG_C)
	psa_selftest();		/* Debug builds: ECDHE primitives check, see above */
#endif

	mbedtls_ssl_config_init(&s_conf);
	if (mbedtls_ssl_config_defaults(&s_conf, MBEDTLS_SSL_IS_CLIENT,
	                                MBEDTLS_SSL_TRANSPORT_STREAM,
	                                MBEDTLS_SSL_PRESET_DEFAULT) != 0)
	{
		return TLS_ERR_INIT;
	}
	mbedtls_ssl_conf_min_tls_version(&s_conf, MBEDTLS_SSL_VERSION_TLS1_2);
	mbedtls_ssl_conf_max_tls_version(&s_conf, MBEDTLS_SSL_VERSION_TLS1_2);
#if MM_TLS_VERIFY
	{
		int roots = load_trusted_roots();		/* after psa_crypto_init(): key parsing uses PSA */

		if (roots == 0)
		{
			Print_Message("\nTLS: no trusted root loaded - HTTPS off");
			return TLS_ERR_INIT;					/* fail closed, never fall back to VERIFY_NONE */
		}
		mbedtls_ssl_conf_ca_chain(&s_conf, &s_ca, NULL);
		mbedtls_ssl_conf_authmode(&s_conf, MBEDTLS_SSL_VERIFY_REQUIRED);
		mbedtls_ssl_conf_verify(&s_conf, verify_cb, NULL);	/* date-only failure -> NT/CT recovery */
		Print_Message("\nTLS: trusted roots loaded = ");
		Print_Number(roots);
	}
#else
	mbedtls_ssl_conf_authmode(&s_conf, MBEDTLS_SSL_VERIFY_NONE);	/* lab builds only (conf_https.h) */
#endif
	mbedtls_ssl_conf_ciphersuites(&s_conf, s_suites);
	mbedtls_ssl_conf_groups(&s_conf, s_groups);
	mbedtls_ssl_conf_session_tickets(&s_conf, MBEDTLS_SSL_SESSION_TICKETS_ENABLED);
	mbedtls_ssl_conf_read_timeout(&s_conf, TLS_READ_TIMEOUT_MS);
#if defined(MBEDTLS_DEBUG_C)
	mbedtls_ssl_conf_dbg(&s_conf, tls_debug, NULL);		/* Debug builds only */
	mbedtls_debug_set_threshold(MM_TLS_DEBUG_LEVEL);
#endif

	mbedtls_ssl_session_init(&s_session);
	s_ready = 1;
#if MM_TLS_VERIFY
	Print_Message("\nTLS: ready (TLS 1.2, VERIFY_REQUIRED)");
#else
	Print_Message("\nTLS: ready (TLS 1.2, VERIFY_NONE - LAB BUILD, server not authenticated)");
#endif
	return 0;
}

/* ---------------------------------------------------------------------------
 * Development builds: log the server certificate SHA-256 fingerprint
 * ------------------------------------------------------------------------- */
#if defined(MM_TLS_LOG_FINGERPRINT) && defined(MBEDTLS_SSL_KEEP_PEER_CERTIFICATE)
static void log_peer_fingerprint(void)
{
	const mbedtls_x509_crt *crt = mbedtls_ssl_get_peer_cert(&s_ssl);	/* NULL when resumed */
	uint8_t hash[32];
	size_t hash_len = 0;
	size_t i;

	if (crt == NULL)
	{
		return;
	}
	if (psa_hash_compute(PSA_ALG_SHA_256, crt->raw.p, crt->raw.len,
	                     hash, sizeof(hash), &hash_len) != PSA_SUCCESS)
	{
		return;
	}
	Print_Message("\nTLS: server cert SHA-256 ");
	for (i = 0; i < hash_len; i++)
	{
		Print_ASCII_HEX((int)hash[i]);
	}
}
#else
#define log_peer_fingerprint()	((void)0)
#endif

/* ---------------------------------------------------------------------------
 * RAM measurement (MM_MEM_STATS=1, see docs/TLS_RAM_Audit.md)
 * Per connection: the pool peak is reset at connect, so "after handshake" is the
 * handshake peak and "after close" is the peak of the whole connection; "used"
 * after close must return to the same value every poll (no leak).
 * Pool numbers need MBEDTLS_MEMORY_DEBUG (Debug library); the stack high-water
 * mark and the negotiated suite are printed in every build.
 * ------------------------------------------------------------------------- */
#if MM_MEM_STATS
static void tls_measure_print(const char *when)
{
	Print_Message("\nTLSMEM ");
	Print_Message(when);
#if defined(MBEDTLS_MEMORY_DEBUG)
	{
		size_t max_used, max_blocks, cur_used, cur_blocks;

		mbedtls_memory_buffer_alloc_max_get(&max_used, &max_blocks);
		mbedtls_memory_buffer_alloc_cur_get(&cur_used, &cur_blocks);
		Print_Message(": pool used ");
		Print_Number((int)cur_used);
		Print_Message(" peak ");
		Print_Number((int)max_used);
		Print_Message(" of ");
		Print_Number((int)TLS_POOL_SIZE);
	}
#endif
	Print_Message(", task stack unused words ");
	Print_Number((int)uxTaskGetStackHighWaterMark(NULL));
	if (s_handshake_done)
	{
		Print_Message(", suite ");
		Print_Message(mbedtls_ssl_get_ciphersuite(&s_ssl));
#if defined(MBEDTLS_SSL_KEEP_PEER_CERTIFICATE)
		{
			const mbedtls_x509_crt *crt = mbedtls_ssl_get_peer_cert(&s_ssl);

			if (crt == NULL)
			{
				Print_Message(", resumed (no certificate)");
			}
			else
			{
				Print_Message(", leaf key ");
				Print_Message(PSA_KEY_TYPE_IS_RSA(mbedtls_pk_get_key_type(&crt->pk)) ? "RSA " : "EC ");
				Print_Number((int)mbedtls_pk_get_bitlen(&crt->pk));
				Print_Message(" bits, cert DER ");
				Print_Number((int)crt->raw.len);
				Print_Message(" B");
			}
		}
#endif
	}
}
#define tls_measure_reset()		mbedtls_memory_buffer_alloc_max_reset()
#else
#define tls_measure_print(w)	((void)0)
#define tls_measure_reset()		((void)0)
#endif

/* ---------------------------------------------------------------------------
 * Per-poll connection
 * ------------------------------------------------------------------------- */
int tls_client_connect(const char *host, uint16_t port)
{
	ip_addr_t ip;
	portTickType t0;
	int ret;

	s_handshake_done = 0;
	s_io.nb = NULL;
#if MM_TLS_VERIFY
	s_date_recovery_active = 0u;
	s_verify_ran = 0u;
#endif
#if defined(MBEDTLS_MEMORY_DEBUG)
	tls_measure_reset();								/* per-connection pool peak */
#endif

	wdt_restart(WDT);									/* DNS, connect and handshake each block */
	if (netconn_gethostbyname(host, &ip) != ERR_OK)
	{
		Print_Message("\nTLS: DNS lookup failed");
		return TLS_ERR_NET;
	}
	s_io.conn = netconn_new(NETCONN_TCP);
	if (s_io.conn == NULL)
	{
		return TLS_ERR_NET;
	}
	wdt_restart(WDT);
	if (netconn_connect(s_io.conn, &ip, port) != ERR_OK)
	{
		ret = TLS_ERR_NET;
		goto fail;
	}
	s_io.t_connect = xTaskGetTickCount();

	mbedtls_ssl_init(&s_ssl);
	s_ssl_active = 1;
	if ((ret = mbedtls_ssl_setup(&s_ssl, &s_conf)) != 0)
	{
		print_err("setup", ret);
		goto fail;
	}
	/* SNI, and (MM_TLS_VERIFY) the name the certificate SAN/CN must match. An IP-address
	 * endpoint cannot match a Frappe certificate: configure the host name. */
	if ((ret = mbedtls_ssl_set_hostname(&s_ssl, host)) != 0)
	{
		print_err("set_hostname", ret);
		goto fail;
	}
	if (s_have_session)
	{
		(void)mbedtls_ssl_set_session(&s_ssl, &s_session);	/* rejected ticket -> full handshake */
	}
	mbedtls_ssl_set_bio(&s_ssl, NULL, bio_send, NULL, bio_recv_timeout);

	wdt_restart(WDT);
	t0 = xTaskGetTickCount();
	while ((ret = mbedtls_ssl_handshake(&s_ssl)) != 0)
	{
		if ((ret != MBEDTLS_ERR_SSL_WANT_READ) && (ret != MBEDTLS_ERR_SSL_WANT_WRITE))
		{
			s_have_session = 0;								/* drop a possibly stale ticket */
			print_err("handshake", ret);
#if MM_TLS_VERIFY
			if (ret == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED)
			{
				print_verify_flags();
			}
#endif
			tls_pool_stats_print();		/* MBEDTLS_MEMORY_DEBUG (Debug) builds: pool state at the failure */
			goto fail;
		}
	}
	s_handshake_done = 1;

	Print_Message("\nTLS: handshake ms = ");
	Print_Number((int)((xTaskGetTickCount() - t0) * portTICK_RATE_MS));
	log_peer_fingerprint();
	tls_measure_print("after handshake");

	/* Keep the session (ticket) for a resumed handshake on the next poll. */
	mbedtls_ssl_session_free(&s_session);
	mbedtls_ssl_session_init(&s_session);
	s_have_session = (mbedtls_ssl_get_session(&s_ssl, &s_session) == 0);

#if MM_TLS_VERIFY
	if (s_date_recovery_active != 0u)
	{
		/* Accepted only because dates were relaxed: use it once to request the time
		 * (tcp_server.c sends "NT":1), then require valid dates. The session is not
		 * kept, so the next poll does a full handshake that checks dates again. */
		s_date_recovery_armed = 0u;
		s_have_session = 0;
		Print_Message("\nTLS: certificate date invalid for RTC - time recovery (NT)");
	}
	else if (s_verify_ran != 0u)
	{
		s_date_recovery_armed = 1u;			/* full handshake, dates passed: clock is good */
	}
	else
	{
		__NOP();							/* resumed session: no certificate check ran */
	}
#endif
	return 0;

fail:
	tls_client_close();
	return ret;
}

int tls_client_write(const unsigned char *buf, size_t len)
{
	size_t done = 0;

	while (done < len)
	{
		int ret = mbedtls_ssl_write(&s_ssl, buf + done, len - done);

		if (ret > 0)
		{
			done += (size_t)ret;
		}
		else if ((ret != MBEDTLS_ERR_SSL_WANT_WRITE) && (ret != MBEDTLS_ERR_SSL_WANT_READ))
		{
			print_err("write", ret);
			return ret;
		}
	}
	return (int)done;
}

int tls_client_read(unsigned char *buf, size_t len)
{
	for (;;)
	{
		int ret = mbedtls_ssl_read(&s_ssl, buf, len);

		if ((ret == MBEDTLS_ERR_SSL_WANT_READ) || (ret == MBEDTLS_ERR_SSL_WANT_WRITE))
		{
			continue;
		}
		if (ret == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY)
		{
			return 0;
		}
		return ret;		/* >0 data, 0 EOF, <0 error (incl. MBEDTLS_ERR_SSL_TIMEOUT) */
	}
}

void tls_client_close(void)
{
	if (s_handshake_done)
	{
		(void)mbedtls_ssl_close_notify(&s_ssl);
	}
	if (s_ssl_active)
	{
		mbedtls_ssl_free(&s_ssl);				/* per-connection memory back to the pool */
		s_ssl_active = 0;
	}
	s_handshake_done = 0;

	if (s_io.nb != NULL)
	{
		netbuf_delete(s_io.nb);
		s_io.nb = NULL;
	}
	if (s_io.conn != NULL)
	{
		netconn_close(s_io.conn);
		netconn_delete(s_io.conn);
		s_io.conn = NULL;
	}
	tls_measure_print("after close");
}

void tls_pool_stats_print(void)
{
#if defined(MBEDTLS_MEMORY_DEBUG)
	size_t max_used, max_blocks, cur_used, cur_blocks;

	mbedtls_memory_buffer_alloc_max_get(&max_used, &max_blocks);
	mbedtls_memory_buffer_alloc_cur_get(&cur_used, &cur_blocks);
	Print_Message("\nTLS pool used/peak/size : ");
	Print_Number((int)cur_used);
	Print_Message(" / ");
	Print_Number((int)max_used);
	Print_Message(" / ");
	Print_Number((int)TLS_POOL_SIZE);
#endif
}

#endif /* USE_HTTPS */
