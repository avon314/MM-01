/*****************************************************************************
*                       Copyright (c)
*              Avon Building Solutions Pvt Ltd
*                   All RIGTHS RESERVED.
*
* Module Name	: tls_platform.c
* Description	: Platform services required by Mbed TLS 4.1 on MM-01.
*				  - mbedtls_ms_time()  (MBEDTLS_PLATFORM_MS_TIME_ALT), _gettimeofday()
*				  - NV seed read/write (MBEDTLS_PLATFORM_NV_SEED_ALT), stored as an
*				    append log in the last 4 KB of internal flash (see "NV seed").
*				  - mm_nv_seed_create_default(): first seed, created on the device.
*				  - Boot-time noise (reset SRAM, unique ID, timing, ADC) that is
*				    mixed into the default seed and into every seed read.
*
* Notes			: Ported from TFW1_BMS_SERVER_R1 (feature/https-client, rev 3).
*				  MM-01 changes: one 4 KB flash block (append log) in place of two
*				  4 KB A/B slots; default seed in place of UART provisioning;
*				  boot noise mixed into every seed read.
*				  Only the client task (Send_Data_Client_To_Server) calls the seed
*				  functions; the noise hooks are called from main() and lwIP.
*
* KNOWN LIMITATION (no TRNG on the SAM4E):
*				  The first seed is built from the firmware constant
*				  MM_TLS_DEFAULT_SEED (readable in the image), the chip unique ID
*				  (readable over SWD/the EEFC) and boot timing / ADC / SRAM noise.
*				  Someone with the firmware image and the device in hand can narrow
*				  the timing part down, so the first seed is guessable with effort.
*				  Every later boot hashes the stored seed together with fresh boot
*				  noise, so the seed gets harder to guess over time, but because
*				  none of these inputs is a certified entropy source it never
*				  reaches the strength of a hardware TRNG. A TRNG would remove this
*				  limitation (register it with mbedtls_entropy_add_source / the PSA
*				  entropy driver interface).
*****************************************************************************/
#include "conf_https.h"

#if USE_HTTPS

#include <string.h>
#include <stdint.h>
#include <stddef.h>
#include <sys/time.h>
#include "asf.h"
#include "FreeRTOS.h"
#include "task.h"
#include "lwip/netif.h"
#include "mbedtls/build_info.h"
#include "mbedtls/platform_time.h"
#include "mbedtls/platform_util.h"
/* mbedtls_sha256_*() are declared only for code that asks for the private
 * identifiers. They are used here because the seed must be hashed BEFORE
 * psa_crypto_init() can run: psa_crypto_init() needs a seed to start. The
 * functions are in libmbedtls41.a anyway (PSA SHA-256 uses them), so this
 * costs no flash. Pinned to the vendored 4.1.1 / TF-PSA-Crypto 1.1.1. */
#define MBEDTLS_DECLARE_PRIVATE_IDENTIFIERS
#include "mbedtls/private/sha256.h"
#include "tls_platform.h"
#include "int_flash.h"
#include <time.h>
#include "user_rtc.h"			/* gb_rtcDateArr[] dd,mm,yy,dow; gb_rtcTimeArr[] h,m,s (local time) */
#include "mm_app.h"				/* dm_dev_info.time_zone_hr/mn */

/* 1 = every seed read returns SHA-256(stored seed || this boot's noise), so each
 * boot adds fresh input to the chain. 0 = the stored seed is used as is (as in
 * TFW1_BMS_SERVER_R1): then every later seed is a fixed function of the first one. */
#ifndef MM_TLS_SEED_MIX_BOOT_NOISE
#define MM_TLS_SEED_MIX_BOOT_NOISE	1
#endif

extern struct netif gs_net_if;	/* ethernet.c */

/* ---------------------------------------------------------------------------
 * Time
 * ------------------------------------------------------------------------- */
mbedtls_ms_time_t mbedtls_ms_time(void)
{
	static uint32_t last_tick;
	static uint32_t wraps;
	uint32_t now = (uint32_t)xTaskGetTickCount();	/* configTICK_RATE_HZ = 1000: 1 tick = 1 ms */

	if (now < last_tick)
	{
		wraps++;									/* 32-bit tick counter wrapped (~49.7 days) */
	}
	last_tick = now;

	return (mbedtls_ms_time_t)((((uint64_t)wraps << 32) | now) * portTICK_RATE_MS);
}

/* Days since 1970-01-01 for a civil date (proleptic Gregorian, H. Hinnant's algorithm). */
static int32_t days_from_civil(int32_t y, uint32_t m, uint32_t d)
{
	int32_t  era;
	uint32_t yoe, doy, doe;

	y  -= (m <= 2u) ? 1 : 0;
	era = y / 400;
	yoe = (uint32_t)(y - (era * 400));
	doy = ((153u * ((m > 2u) ? (m - 3u) : (m + 9u))) + 2u) / 5u + d - 1u;
	doe = (yoe * 365u) + (yoe / 4u) - (yoe / 100u) + doy;
	return (era * 146097) + (int32_t)doe - 719468;
}

/* DS1339A RTC (local time, 2-digit year) -> UTC seconds since 1970.
 * Returns 0 (1970) when the RTC fields are not a valid date/time, so a certificate
 * check fails as FUTURE and tls_client.c runs the NT/CT time recovery.
 * The time-zone encoding is the one used by core_sntp.c convert_unix_to_ist():
 * time_zone_hr 244..255 = -12..-1 h (two's complement), time_zone_mn added with the
 * same sign. The arrays are updated once a second by another task; a read during a
 * rollover can be off by one unit for that instant (harmless for certificate dates).
 * 32-bit time_t (newlib): valid until 2038-01-19. */
static time_t rtc_to_utc(void)
{
	uint8_t dd = gb_rtcDateArr[0];
	uint8_t mm = gb_rtcDateArr[1];
	uint8_t yy = gb_rtcDateArr[2];
	uint8_t hh = gb_rtcTimeArr[0];
	uint8_t mi = gb_rtcTimeArr[1];
	uint8_t ss = gb_rtcTimeArr[2];
	int32_t t;
	int32_t tz;

	if ((dd < 1u) || (dd > 31u) || (mm < 1u) || (mm > 12u) || (yy > 99u) ||
	    (hh > 23u) || (mi > 59u) || (ss > 59u))
	{
		return 0;
	}
	t = (days_from_civil(2000 + (int32_t)yy, mm, dd) * 86400) +
	    ((int32_t)hh * 3600) + ((int32_t)mi * 60) + (int32_t)ss;

	if (dm_dev_info.time_zone_hr >= 244u)
	{
		uint8_t neg = (uint8_t)~(uint8_t)(dm_dev_info.time_zone_hr - 1u);
		tz = -(((int32_t)neg * 3600) + ((int32_t)dm_dev_info.time_zone_mn * 60));
	}
	else
	{
		tz = ((int32_t)dm_dev_info.time_zone_hr * 3600) + ((int32_t)dm_dev_info.time_zone_mn * 60);
	}
	return (time_t)(t - tz);					/* local - offset = UTC */
}

/* MBEDTLS_PLATFORM_GMTIME_R_ALT: UTC seconds -> broken-down time, for the
 * certificate date check. Own code instead of newlib gmtime(): no static buffer,
 * no lock, no malloc. */
struct tm *mbedtls_platform_gmtime_r(const mbedtls_time_t *tt, struct tm *tm_buf)
{
	int32_t  t = (int32_t)*tt;
	int32_t  z, era;
	uint32_t sec, doe, yoe, doy, mp, m;

	if ((tt == NULL) || (tm_buf == NULL) || (t < 0))
	{
		return NULL;							/* x509: "cannot read time" = expired */
	}
	z   = (t / 86400) + 719468;
	sec = (uint32_t)(t % 86400);
	era = z / 146097;
	doe = (uint32_t)(z - (era * 146097));
	yoe = (doe - (doe / 1460u) + (doe / 36524u) - (doe / 146096u)) / 365u;
	doy = doe - ((365u * yoe) + (yoe / 4u) - (yoe / 100u));
	mp  = ((5u * doy) + 2u) / 153u;
	m   = (mp < 10u) ? (mp + 3u) : (mp - 9u);

	memset(tm_buf, 0, sizeof(*tm_buf));
	tm_buf->tm_year = ((int)yoe + (int)(era * 400) + ((m <= 2u) ? 1 : 0)) - 1900;
	tm_buf->tm_mon  = (int)m - 1;
	tm_buf->tm_mday = (int)(doy - (((153u * mp) + 2u) / 5u) + 1u);
	tm_buf->tm_hour = (int)(sec / 3600u);
	tm_buf->tm_min  = (int)((sec % 3600u) / 60u);
	tm_buf->tm_sec  = (int)(sec % 60u);
	return tm_buf;
}

/* newlib time() -> _gettimeofday(): wall clock from the DS1339A RTC, in UTC.
 * Mbed TLS uses time() for certificate dates (MBEDTLS_HAVE_TIME_DATE) and session
 * age; nothing else in the firmware calls time(). Timeouts use mbedtls_ms_time()
 * (uptime) above. */
int _gettimeofday(struct timeval *tv, void *tz);
int _gettimeofday(struct timeval *tv, void *tz)
{
	(void)tz;
	if (tv != NULL)
	{
		tv->tv_sec  = rtc_to_utc();
		tv->tv_usec = 0;
	}
	return 0;
}

/* ---------------------------------------------------------------------------
 * Boot noise
 * None of these is a real entropy source; together they make the seed differ
 * between devices and between boots. See KNOWN LIMITATION above.
 * ------------------------------------------------------------------------- */
#define RESET_NOISE_WORDS		256u	/* 1 KB at the bottom of the main stack */
#define ADC_NOISE_SAMPLES		128u
#define AFEC_TEMP_CHANNEL		15u		/* AFEC0 internal temperature sensor */
#define AFEC_PRESCAL			5u		/* 120 MHz / ((5+1)*2) = 10 MHz AFEC clock */
#define AFEC_EOC_TIMEOUT		10000u	/* polls; a conversion takes ~2-3 us */

extern uint32_t _sstack;				/* linker script: bottom of the main stack */

static uint32_t			s_reset_fold[8];
static uint32_t			s_net_events[4];
static volatile uint32_t s_net_event_count;
static uint8_t			s_noise[32];
static uint8_t			s_noise_ready;

/*****************************************************************************
* Function name	: void mm_tls_capture_reset_noise(void)
* Description	: Called first in main(). The bottom of the main stack (.stack)
*				  is not initialised by the startup code and main() has not used
*				  it yet, so it still holds the SRAM content from power-up (or
*				  from before a warm reset). Folded into 32 bytes for later.
*				  Also starts the DWT cycle counter used for timing samples.
*****************************************************************************/
void mm_tls_capture_reset_noise(void)
{
	const volatile uint32_t *p = (const volatile uint32_t *)&_sstack;
	uint32_t i;

	CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
	DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;

	for (i = 0u; i < RESET_NOISE_WORDS; i++)
	{
		uint32_t a = s_reset_fold[i & 7u];
		s_reset_fold[i & 7u] = ((a << 7) | (a >> 25)) ^ p[i];
	}
}

/*****************************************************************************
* Function name	: void mm_tls_note_net_event(void)
* Description	: Called from the Ethernet link and DHCP/status callbacks (tcpip
*				  thread). Records the cycle counter and tick at that moment.
*****************************************************************************/
void mm_tls_note_net_event(void)
{
	uint32_t n = s_net_event_count;

	s_net_events[n & 3u] ^= DWT->CYCCNT ^ ((uint32_t)xTaskGetTickCount() << 16);
	s_net_event_count = n + 1u;
}

static void afec_open(void)
{
	pmc_enable_periph_clk(ID_AFEC0);
	AFEC0->AFEC_CR = AFEC_CR_SWRST;
	AFEC0->AFEC_MR = AFEC_MR_PRESCAL(AFEC_PRESCAL) | AFEC_MR_STARTUP_SUT64 |
	                 AFEC_MR_TRACKTIM(2) | AFEC_MR_TRANSFER(1);	/* software trigger */
	AFEC0->AFEC_EMR = AFEC_EMR_RES_NO_AVERAGE | AFEC_EMR_TAG | AFEC_EMR_STM;
	AFEC0->AFEC_ACR = AFEC_ACR_IBCTL(1);
	AFEC0->AFEC_TEMPMR = 0;									/* no RTC-triggered conversions */
	AFEC0->AFEC_CSELR = AFEC_CSELR_CSEL(AFEC_TEMP_CHANNEL);
	AFEC0->AFEC_COCR = AFEC_COCR_AOFF(0x800);				/* mid-scale offset */
	AFEC0->AFEC_CHER = AFEC_CHER_CH15;
}

static void afec_close(void)
{
	AFEC0->AFEC_CHDR = AFEC_CHER_CH15;
	AFEC0->AFEC_CR = AFEC_CR_SWRST;
	pmc_disable_periph_clk(ID_AFEC0);
}

/* One conversion: 0..4095, or 0xFFFFFFFF on timeout. */
static uint32_t afec_sample(void)
{
	uint32_t n = 0u;

	AFEC0->AFEC_CR = AFEC_CR_START;
	while ((AFEC0->AFEC_ISR & AFEC_ISR_EOC15) == 0u)
	{
		if (++n > AFEC_EOC_TIMEOUT)
		{
			return 0xFFFFFFFFu;
		}
	}
	return AFEC0->AFEC_CDR & AFEC_CDR_DATA_Msk;				/* reading clears EOC */
}

static void sha_u32(mbedtls_sha256_context *sha, uint32_t v)
{
	(void)mbedtls_sha256_update(sha, (const unsigned char *)&v, sizeof(v));
}

/*****************************************************************************
* Function name	: static void collect_noise_once(void)
* Description	: s_noise = SHA-256( unique ID || reset SRAM fold || network event
*				  timing || tick, cycle counter, IP/MAC || ADC samples with the
*				  cycle counter at each sample || cycle counter at the end ).
*				  Runs once per boot, at the first TLS connect (network is up).
*****************************************************************************/
static void collect_noise_once(void)
{
	mbedtls_sha256_context sha;
	uint32_t uid[4];
	uint32_t i;

	if (s_noise_ready)
	{
		return;
	}
	mbedtls_sha256_init(&sha);
	(void)mbedtls_sha256_starts(&sha, 0);

	Int_Flash_Read_Unique_ID(uid);
	(void)mbedtls_sha256_update(&sha, (const unsigned char *)uid, sizeof(uid));
	(void)mbedtls_sha256_update(&sha, (const unsigned char *)s_reset_fold, sizeof(s_reset_fold));
	(void)mbedtls_sha256_update(&sha, (const unsigned char *)s_net_events, sizeof(s_net_events));
	sha_u32(&sha, s_net_event_count);
	sha_u32(&sha, (uint32_t)xTaskGetTickCount());
	sha_u32(&sha, DWT->CYCCNT);
	sha_u32(&sha, gs_net_if.ip_addr.addr);
	(void)mbedtls_sha256_update(&sha, gs_net_if.hwaddr, sizeof(gs_net_if.hwaddr));

	afec_open();
	(void)afec_sample();									/* discard first conversion */
	for (i = 0u; i < ADC_NOISE_SAMPLES; i++)
	{
		sha_u32(&sha, afec_sample() ^ (DWT->CYCCNT << 12));
	}
	afec_close();
	sha_u32(&sha, DWT->CYCCNT);

	(void)mbedtls_sha256_finish(&sha, s_noise);
	mbedtls_sha256_free(&sha);
	mbedtls_platform_zeroize(uid, sizeof(uid));
	mbedtls_platform_zeroize(s_reset_fold, sizeof(s_reset_fold));
	s_noise_ready = 1;
}

/* out = SHA-256(a || b), both 32 bytes. */
static void sha256_pair(const uint8_t *a, const uint8_t *b, uint8_t *out)
{
	mbedtls_sha256_context sha;

	mbedtls_sha256_init(&sha);
	(void)mbedtls_sha256_starts(&sha, 0);
	(void)mbedtls_sha256_update(&sha, a, 32u);
	(void)mbedtls_sha256_update(&sha, b, 32u);
	(void)mbedtls_sha256_finish(&sha, out);
	mbedtls_sha256_free(&sha);
}

/* ---------------------------------------------------------------------------
 * NV seed: append log in the last 4 KB of internal flash.
 * The 4 KB block holds 8 pages; each page holds one record. A write goes to
 * the next erased page after the newest valid record; only when the block is
 * full is it erased (every 8th write, i.e. about every 8th boot) and the
 * record goes to page 0. A record that was cut by a power loss fails its CRC
 * and is skipped. The newest valid record (highest sequence) is current.
 * Power loss during the erase itself loses the seed: the next boot then
 * creates a new default seed (fresh noise) - an old seed is never reused.
 * The block is outside the application image (which ends far below 1 MB);
 * the Dor-2300 bootloader source reserves the last 16 KB but does not use it.
 * ------------------------------------------------------------------------- */
#define SEED_MAGIC		0x4D4D5345u				/* "MMSE" */
#define SEED_BLOCK		0x004FF000u				/* last 4 KB of the 1 MB flash */
#define SEED_BLOCK_SIZE	4096u
#define SEED_SLOTS		(SEED_BLOCK_SIZE / IFLASH_PAGE_SIZE)

typedef struct
{
	uint32_t magic;
	uint32_t seq;								/* higher = newer */
	uint8_t  seed[MM_NV_SEED_LEN];
	uint32_t crc;								/* CRC-32 over magic..seed */
} mm_seed_rec_t;

static uint32_t crc32_calc(const void *data, size_t len)
{
	const uint8_t *p = (const uint8_t *)data;
	uint32_t crc = 0xFFFFFFFFu;
	size_t i;
	int b;

	for (i = 0u; i < len; i++)
	{
		crc ^= p[i];
		for (b = 0; b < 8; b++)
		{
			crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)(-(int32_t)(crc & 1u)));
		}
	}
	return ~crc;
}

static const mm_seed_rec_t *slot_rec(uint32_t i)
{
	return (const mm_seed_rec_t *)(SEED_BLOCK + (i * IFLASH_PAGE_SIZE));
}

static int slot_valid(uint32_t i)
{
	const mm_seed_rec_t *r = slot_rec(i);

	return (r->magic == SEED_MAGIC) &&
	       (r->crc == crc32_calc(r, offsetof(mm_seed_rec_t, crc)));
}

static int slot_erased(uint32_t i)
{
	const uint32_t *w = (const uint32_t *)slot_rec(i);
	uint32_t k;

	for (k = 0u; k < (IFLASH_PAGE_SIZE / 4u); k++)
	{
		if (w[k] != 0xFFFFFFFFu)
		{
			return 0;
		}
	}
	return 1;
}

/* Index of the newest valid record, or -1. */
static int newest_valid_slot(void)
{
	int best = -1;
	uint32_t i;

	for (i = 0u; i < SEED_SLOTS; i++)
	{
		if (slot_valid(i) && ((best < 0) || (slot_rec(i)->seq > slot_rec((uint32_t)best)->seq)))
		{
			best = (int)i;
		}
	}
	return best;
}

#if MM_TLS_TEST_FIXED_SEED
/* TEST ONLY (conf_https.h): fixed seed, flash not used. NOT SECURE. */
static const uint8_t s_test_seed[MM_NV_SEED_LEN] =
{
	0x4E, 0x8F, 0x29, 0xC1, 0xA0, 0xB3, 0xE7, 0xD6, 0xF4, 0xC2, 0xB1, 0xA9, 0x83, 0x72, 0x65, 0x41,
	0x0F, 0xED, 0xCB, 0xA9, 0x87, 0x65, 0x43, 0x21, 0x0F, 0xED, 0xCB, 0xA9, 0x87, 0x65, 0x43, 0x21
};

int mm_nv_seed_present(void)
{
	(void)newest_valid_slot;		/* flash code kept for MM_TLS_TEST_FIXED_SEED = 0 */
	(void)slot_erased;
	(void)collect_noise_once;
	(void)sha256_pair;
	return 1;
}

int mm_nv_seed_create_default(void)
{
	return 0;
}

int mm_nv_seed_read(unsigned char *buf, size_t len)
{
	if (len > MM_NV_SEED_LEN)
	{
		return -1;
	}
	memcpy(buf, s_test_seed, len);
	return (int)len;
}

int mm_nv_seed_write(unsigned char *buf, size_t len)
{
	(void)buf;						/* flash is not written in test mode */
	return (len > MM_NV_SEED_LEN) ? -1 : (int)len;
}

#else /* seed in internal flash */

int mm_nv_seed_present(void)
{
	return newest_valid_slot() >= 0;
}

int mm_nv_seed_read(unsigned char *buf, size_t len)
{
	int cur = newest_valid_slot();

	if ((cur < 0) || (len > MM_NV_SEED_LEN))
	{
		return -1;								/* no seed: TLS stays disabled */
	}
#if MM_TLS_SEED_MIX_BOOT_NOISE
	{
		uint8_t mixed[32];

		collect_noise_once();
		sha256_pair(slot_rec((uint32_t)cur)->seed, s_noise, mixed);
		memcpy(buf, mixed, len);
		mbedtls_platform_zeroize(mixed, sizeof(mixed));
	}
#else
	memcpy(buf, slot_rec((uint32_t)cur)->seed, len);
#endif
	return (int)len;
}

int mm_nv_seed_write(unsigned char *buf, size_t len)
{
	int cur = newest_valid_slot();
	uint32_t seq = (cur >= 0) ? (slot_rec((uint32_t)cur)->seq + 1u) : 1u;
	uint32_t i = (cur >= 0) ? ((uint32_t)cur + 1u) : 0u;
	uint32_t target = SEED_SLOTS;
	mm_seed_rec_t rec;
	int ok = 1;

	if (len > MM_NV_SEED_LEN)
	{
		return -1;
	}

	memset(&rec, 0, sizeof(rec));
	rec.magic = SEED_MAGIC;
	rec.seq   = seq;
	memcpy(rec.seed, buf, len);
	rec.crc   = crc32_calc(&rec, offsetof(mm_seed_rec_t, crc));

	for (; i < SEED_SLOTS; i++)
	{
		if (slot_erased(i))
		{
			target = i;
			break;
		}
	}
	if (target == SEED_SLOTS)					/* block full: erase, start again at page 0 */
	{
		ok = (Int_Flash_Erase_4K(SEED_BLOCK) == 0);
		target = 0u;
	}

	ok = ok &&
	     (Int_Flash_Write_Page(SEED_BLOCK + (target * IFLASH_PAGE_SIZE), &rec, sizeof(rec)) == 0) &&
	     (memcmp(slot_rec(target), &rec, sizeof(rec)) == 0);

	mbedtls_platform_zeroize(&rec, sizeof(rec));
	return ok ? (int)len : -1;
}

/*****************************************************************************
* Function name	: int mm_nv_seed_create_default(void)
* Returns		: 0 = seed created and verified, -1 = flash error.
* Description	: First seed on a device with no valid seed record:
*				  SHA-256( MM_TLS_DEFAULT_SEED || boot noise ), stored with
*				  mm_nv_seed_write(). Called from tls_platform_init() at the first
*				  TLS connect, i.e. after the Ethernet link and DHCP are up.
*				  On failure HTTPS stays off for this poll and is retried at the
*				  next one; the constant alone is never used as a seed.
*****************************************************************************/
int mm_nv_seed_create_default(void)
{
	static const uint8_t k_default[MM_NV_SEED_LEN] = MM_TLS_DEFAULT_SEED;
	uint8_t seed[MM_NV_SEED_LEN];
	int ret;

	collect_noise_once();
	sha256_pair(k_default, s_noise, seed);
	ret = (mm_nv_seed_write(seed, sizeof(seed)) == (int)sizeof(seed)) ? 0 : -1;
	mbedtls_platform_zeroize(seed, sizeof(seed));
	return ret;
}

#endif /* MM_TLS_TEST_FIXED_SEED */

#endif /* USE_HTTPS */
