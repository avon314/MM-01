/*****************************************************************************
*                       Copyright (c)
*              Avon Building Solutions Pvt Ltd
*                   All RIGTHS RESERVED.
*
* Module Name	: int_flash.c
* Description	: Minimal internal-flash (EEFC) driver: unlock, erase 8 pages,
*				  write one page, read the unique identifier. Used only for the
*				  TLS NV seed in the last 4 KB of flash (0x004FF000 - 0x004FFFFF).
*
* Notes			: Ported from TFW1_BMS_SERVER_R1 (feature/https-client, rev 3);
*				  Int_Flash_Read_Unique_ID() added for MM-01.
*				  The SAM4E has a single flash bank, so code must not execute from
*				  flash while a command runs. The command/poll routines are placed in
*				  RAM (.ramfunc, copied by the startup code via .relocate) and
*				  interrupts are disabled for the duration of each command
*				  (interrupt vectors and handlers live in flash).
*				  EPA with 8 pages (FARG[1:0] = 1): the smallest erase outside the
*				  two small 8 KB sectors at the start of flash.
*****************************************************************************/
#include <string.h>
#include "asf.h"
#include "int_flash.h"

#define EFC_ERR_MASK	(EEFC_FSR_FCMDE | EEFC_FSR_FLOCKE | EEFC_FSR_FLERR)
#define EPA_8_PAGES		(1u)
#define EEFC_FMR_SCOD	(0x1u << 16)	/* Sequential Code Optimization Disable */

/* Runs from RAM: start the command and wait until the flash is ready again. */
RAMFUNC __attribute__((noinline)) static uint32_t efc_cmd_ram(uint32_t fcr)
{
	uint32_t status;

	EFC->EEFC_FCR = fcr;
	do
	{
		status = EFC->EEFC_FSR;
	} while ((status & EEFC_FSR_FRDY) != EEFC_FSR_FRDY);

	return status & EFC_ERR_MASK;
}

/* Runs from RAM: while the unique ID is mapped at IFLASH_ADDR, flash code
 * cannot be read (same sequence as ASF efc_perform_read_sequence()). */
RAMFUNC __attribute__((noinline)) static void efc_read_uid_ram(volatile uint32_t *uid)
{
	volatile const uint32_t *src = (volatile const uint32_t *)IFLASH_ADDR;

	EFC->EEFC_FCR = EEFC_FCR_FKEY_PASSWD | EEFC_FCR_FCMD_STUI;
	while ((EFC->EEFC_FSR & EEFC_FSR_FRDY) == EEFC_FSR_FRDY)
	{
		/* wait until the unique ID is mapped (FRDY falls) */
	}
	uid[0] = src[0];
	uid[1] = src[1];
	uid[2] = src[2];
	uid[3] = src[3];

	EFC->EEFC_FCR = EEFC_FCR_FKEY_PASSWD | EEFC_FCR_FCMD_SPUI;
	while ((EFC->EEFC_FSR & EEFC_FSR_FRDY) != EEFC_FSR_FRDY)
	{
		/* wait until the flash array is mapped again */
	}
}

static uint32_t efc_cmd(uint32_t cmd, uint32_t arg)
{
	uint32_t primask = __get_PRIMASK();
	uint32_t status;

	__disable_irq();
	while ((EFC->EEFC_FSR & EEFC_FSR_FRDY) != EEFC_FSR_FRDY)
	{
		/* wait for any previous operation */
	}
	status = efc_cmd_ram(EEFC_FCR_FKEY_PASSWD | EEFC_FCR_FARG(arg) | cmd);
	if (primask == 0u)
	{
		__enable_irq();
	}
	return status;
}

static uint32_t page_number(uint32_t addr)
{
	return (addr - IFLASH_ADDR) / IFLASH_PAGE_SIZE;
}

/*****************************************************************************
* Function name	: int Int_Flash_Erase_4K(uint32_t addr)
* Returns		: 0 = OK, -1 = error.
* Arguments		: addr - 4 KB aligned flash address.
* Description	: Clears the lock bit of the region, then erases 8 pages (4 KB).
*****************************************************************************/
int Int_Flash_Erase_4K(uint32_t addr)
{
	if ((addr < IFLASH_ADDR) || ((addr & 0xFFFu) != 0u))
	{
		return -1;
	}
	if (efc_cmd(EEFC_FCR_FCMD_CLB, page_number(addr)) != 0u)
	{
		return -1;
	}
	return (efc_cmd(EEFC_FCR_FCMD_EPA, page_number(addr) | EPA_8_PAGES) == 0u) ? 0 : -1;
}

/*****************************************************************************
* Function name	: int Int_Flash_Write_Page(uint32_t addr, const void *data, uint32_t len)
* Returns		: 0 = OK, -1 = error.
* Arguments		: addr - page aligned address of an ERASED page.
*				  data/len - up to IFLASH_PAGE_SIZE bytes; the rest of the page
*				  stays 0xFF.
* Description	: Fills the page latch buffer with 32-bit writes, then programs it.
*****************************************************************************/
int Int_Flash_Write_Page(uint32_t addr, const void *data, uint32_t len)
{
	static uint32_t page[IFLASH_PAGE_SIZE / 4u];
	volatile uint32_t *dst = (volatile uint32_t *)addr;
	uint32_t i;

	if ((addr < IFLASH_ADDR) || ((addr % IFLASH_PAGE_SIZE) != 0u) || (len > IFLASH_PAGE_SIZE))
	{
		return -1;
	}
	memset(page, 0xFF, sizeof(page));
	memcpy(page, data, len);

	for (i = 0u; i < (IFLASH_PAGE_SIZE / 4u); i++)
	{
		dst[i] = page[i];				/* goes to the latch buffer */
	}
	__DSB();

	return (efc_cmd(EEFC_FCR_FCMD_WP, page_number(addr)) == 0u) ? 0 : -1;
}

/*****************************************************************************
* Function name	: void Int_Flash_Read_Unique_ID(uint32_t uid[4])
* Returns		: Nothing.
* Arguments		: uid - receives the 128-bit unique identifier.
* Description	: EEFC "Start/Stop Read Unique Identifier" (STUI/SPUI).
*				  Interrupts are off for the few microseconds the ID is mapped.
*****************************************************************************/
void Int_Flash_Read_Unique_ID(uint32_t uid[4])
{
	uint32_t primask = __get_PRIMASK();
	uint32_t fmr;
	volatile uint32_t tmp[4];

	__disable_irq();
	while ((EFC->EEFC_FSR & EEFC_FSR_FRDY) != EEFC_FSR_FRDY)
	{
		/* wait for any previous operation */
	}
	fmr = EFC->EEFC_FMR;
	EFC->EEFC_FMR = fmr | EEFC_FMR_SCOD;
	efc_read_uid_ram(tmp);
	EFC->EEFC_FMR = fmr;
	if (primask == 0u)
	{
		__enable_irq();
	}
	uid[0] = tmp[0];
	uid[1] = tmp[1];
	uid[2] = tmp[2];
	uid[3] = tmp[3];
}
