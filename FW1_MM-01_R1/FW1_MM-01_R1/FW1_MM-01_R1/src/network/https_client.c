/*****************************************************************************
*                       Copyright (c)
*              Avon Building Solutions Pvt Ltd
*                   All RIGTHS RESERVED.
*
* Module Name	: https_client.c
* Description	: HTTP/1.1 request and response handling for the server client
*				  task over net_xport (TLS 1.2 with USE_HTTPS = 1).
*				  - Https_Client_Endpoint(): parses ServerCfg.server_endpoint.
*				  - Https_Client_Send_Request(): writes the POST headers and the
*				    JSON body ("Authorization: token <token>").
*				  - Https_Client_Read_Body(): reads the response and copies the body.
*				  - Https_Mem_Stats_Print(): RAM figures (MM_MEM_STATS = 1).
*
* Notes			: Ported from TFW1_BMS_SERVER_R1 https_client.c (rev 3). The task
*				  loop itself stays in tcp_server.c (Send_Data_Client_To_Server),
*				  because it uses the application's trigger, semaphore and JSON
*				  buffers. This task is the ONLY one that calls TLS / crypto
*				  functions, so Mbed TLS threading support stays off.
*				  Https_Client_Read_Body() does not decode
*				  "Transfer-Encoding: chunked" (same as the plain-HTTP code).
*****************************************************************************/
#include <string.h>
#include <stdio.h>
#include "asf.h"
#include "FreeRTOS.h"
#include "task.h"
#include "conf_https.h"
#include "user_uart.h"
#include "net_xport.h"
#include "url_parse.h"
#include "tls_client.h"
#include "newlib_lock.h"
#include "https_client.h"

/*****************************************************************************
* Function name	: int Https_Client_Endpoint(const char *cfg, mm_url_t *ep,
*				                            char *host_hdr, size_t host_hdr_sz)
* Returns		: 0 = valid endpoint, -1 = invalid.
* Arguments		: cfg - configured endpoint (ServerCfg.server_endpoint).
* Description	: Parses "[https://]host[:port][/path]" (url_parse.c; the old
*				  "a.b.c.d:port" form is still accepted, http:// is rejected in an
*				  HTTPS build) and builds the Host header value. Prints the result.
*****************************************************************************/
int Https_Client_Endpoint(const char *cfg, mm_url_t *ep, char *host_hdr, size_t host_hdr_sz)
{
	if (url_parse(cfg, ep) != 0)
	{
		Print_Message("\nError in the configured server endpoint.");
		#if USE_HTTPS
		Print_Message(" (HTTPS build: http:// endpoints are rejected)");
		#endif
		return -1;
	}
	url_host_header(ep, host_hdr, host_hdr_sz);
	Print_Message("\nServer : ");
	Print_Message(ep->host);
	Print_Message(":");
	Print_Number(ep->port);
	Print_Message(ep->path);
	return 0;
}

/*****************************************************************************
* Function name	: int Https_Client_Send_Request(...)
* Returns		: 0 = sent, -1 = headers do not fit hdr_buf, -2 = write failed.
* Arguments		: ep, host_hdr - from Https_Client_Endpoint().
*				  token - sent as "Authorization: token <token>".
*				  json - request body (NUL terminated).
*				  hdr_buf/hdr_buf_sz - work buffer for the headers; on return it
*				  holds the headers for the debug print.
* Description	: Same request as the plain-HTTP template in tcp_server.c. Headers
*				  and body are written separately (two TLS records), so no buffer
*				  for the whole request is needed.
*****************************************************************************/
int Https_Client_Send_Request(const mm_url_t *ep, const char *host_hdr, const char *token,
                              const char *json, char *hdr_buf, size_t hdr_buf_sz)
{
	int json_len = (int)strlen(json);
	int hdr_len;

	hdr_len = snprintf(hdr_buf, hdr_buf_sz,
		"POST %s HTTP/1.1\r\n"
		"Host: %s\r\n"
		"Content-Type: application/json\r\n"
		"Authorization: token %s\r\n"
		"Content-Length: %d\r\n"
		"Connection: close\r\n\r\n",
		ep->path, host_hdr, token, json_len);
	if ((hdr_len < 0) || (hdr_len >= (int)hdr_buf_sz))
	{
		Print_Message("\nHTTP headers too long for the buffer.");
		return -1;
	}
	if (net_xport_write((const unsigned char *)hdr_buf, hdr_len) != hdr_len)
	{
		return -2;
	}
	if ((json_len > 0) && (net_xport_write((const unsigned char *)json, json_len) != json_len))
	{
		return -2;
	}
	return 0;
}

/*****************************************************************************
* Function name	: int Https_Client_Read_Body(char *out, size_t out_sz)
* Returns		: Body length, or -1 if no complete header / no response.
* Description	: Reads the HTTP response through net_xport until the server closes
*				  or the read times out, finds the end of the headers ("\r\n\r\n")
*				  even across read boundaries, copies the body into out (bounded;
*				  the rest is dropped) and NUL-terminates it.
*				  From TFW1_BMS_SERVER_R1 http_read_body().
*****************************************************************************/
int Https_Client_Read_Body(char *out, size_t out_sz)
{
	static unsigned char chunk[512];
	static const char eoh[4] = { '\r', '\n', '\r', '\n' };
	U8 match = 0;
	U8 in_body = 0;
	size_t total = 0;
	int n;
	int i;

	while ((n = net_xport_read(chunk, sizeof(chunk))) > 0)
	{
		wdt_restart(WDT);	// Restart the watch dog timer. Otherwise controller will restart.
		for (i = 0; i < n; i++)
		{
			if (in_body == 0)
			{
				if (chunk[i] == (unsigned char)eoh[match])
				{
					match++;
				}
				else
				{
					match = (chunk[i] == '\r') ? 1 : 0;
				}
				if (match == 4)
				{
					in_body = 1;
				}
			}
			else if (total < (out_sz - 1u))
			{
				out[total++] = (char)chunk[i];
			}
			else
			{
				__NOP();	// Body larger than the buffer: the rest is dropped.
			}
		}
	}
	out[total] = '\0';
	return (in_body != 0) ? (int)total : -1;
}

/*****************************************************************************
* Function name	: void Https_Mem_Stats_Print(void)
* Description	: Prints FreeRTOS heap, client-task stack, newlib heap and (HTTPS
*				  builds with the Debug library) TLS pool usage after every poll.
*				  Enabled with MM_MEM_STATS=1 (newlib_lock.h / project symbols).
*****************************************************************************/
void Https_Mem_Stats_Print(void)
{
#if MM_MEM_STATS
	Print_Message("\nFreeRTOS heap free / size : ");
	Print_Number((int)xPortGetFreeHeapSize());
	Print_Message(" / ");
	Print_Number((int)configTOTAL_HEAP_SIZE);
	Print_Message("\nClient stack unused words : ");
	Print_Number((int)uxTaskGetStackHighWaterMark(NULL));
	Print_Message("\nnewlib heap top : ");
	Print_Number((int)(U32)mm_sbrk_top());
	#if USE_HTTPS
	tls_pool_stats_print();
	#endif
#endif
}
