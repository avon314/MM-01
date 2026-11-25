/*****************************************************************************
* Module Name	: https_client.h
* Description	: HTTPS request/response helpers for the server client task
*				  (Send_Data_Client_To_Server in tcp_server.c).
*****************************************************************************/
#ifndef HTTPS_CLIENT_H_
#define HTTPS_CLIENT_H_

#include <stddef.h>
#include "conf_https.h"
#include "url_parse.h"
#include "newlib_lock.h"		/* MM_MEM_STATS */

/* Stack of the client task with USE_HTTPS = 1: 2048 words (8 KB), the measured
 * value from TFW1_BMS_SERVER_R1. Trim it after measuring with MM_MEM_STATS=1
 * (uxTaskGetStackHighWaterMark). The plain-HTTP build keeps 1536 words. */
#define HTTPS_CLIENT_STACK_WORDS	(2048u)

int  Https_Client_Endpoint(const char *cfg, mm_url_t *ep, char *host_hdr, size_t host_hdr_sz);
int  Https_Client_Send_Request(const mm_url_t *ep, const char *host_hdr, const char *token,
                               const char *json, char *hdr_buf, size_t hdr_buf_sz);
int  Https_Client_Read_Body(char *out, size_t out_sz);
void Https_Mem_Stats_Print(void);

#endif /* HTTPS_CLIENT_H_ */
