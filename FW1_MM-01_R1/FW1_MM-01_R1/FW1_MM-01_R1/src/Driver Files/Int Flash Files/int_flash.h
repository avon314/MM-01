/*****************************************************************************
* Module Name	: int_flash.h
* Description	: Minimal internal-flash (EEFC) driver for the TLS entropy seed:
*				  erase 4 KB, write one page, read the 128-bit unique ID.
*****************************************************************************/
#ifndef INT_FLASH_H_
#define INT_FLASH_H_

#include <stdint.h>

int  Int_Flash_Erase_4K(uint32_t addr);
int  Int_Flash_Write_Page(uint32_t addr, const void *data, uint32_t len);
void Int_Flash_Read_Unique_ID(uint32_t uid[4]);

#endif /* INT_FLASH_H_ */
