/*****************************************************************************
* Module Name	: tls_platform.h
* Description	: Platform services for Mbed TLS on MM-01: millisecond time,
*				  NV entropy seed (append log in the last 4 KB of internal flash),
*				  default seed created on the device, boot-time noise.
*****************************************************************************/
#ifndef TLS_PLATFORM_H_
#define TLS_PLATFORM_H_

#include <stddef.h>
#include "conf_https.h"

#if USE_HTTPS

#define MM_NV_SEED_LEN		32u		/* MBEDTLS_ENTROPY_BLOCK_SIZE with SHA-256 RNG hash */

void mm_tls_capture_reset_noise(void);	/* first statement of main(): SRAM content at reset */
void mm_tls_note_net_event(void);		/* Ethernet link / DHCP callbacks: event timing */

int  mm_nv_seed_present(void);
int  mm_nv_seed_create_default(void);					/* 0 = created and verified */
int  mm_nv_seed_read(unsigned char *buf, size_t len);	/* Mbed TLS callback */
int  mm_nv_seed_write(unsigned char *buf, size_t len);	/* Mbed TLS callback */

#else

#define mm_tls_capture_reset_noise()	((void)0)
#define mm_tls_note_net_event()			((void)0)

#endif /* USE_HTTPS */
#endif /* TLS_PLATFORM_H_ */
