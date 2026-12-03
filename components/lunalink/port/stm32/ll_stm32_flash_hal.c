/* HAL flash driver glue for ll_flash_store. Select the family with LL_STM32_FAMILY_F4 or LL_STM32_FAMILY_L4. */
#include <string.h>
#include "ll_stm32_port.h"

#if defined(LL_STM32_FAMILY_F4)
#include "stm32f4xx_hal.h"
#define UNIT 4u
#elif defined(LL_STM32_FAMILY_L4)
#include "stm32l4xx_hal.h"
#define UNIT 8u
#else
#error "Define LL_STM32_FAMILY_F4 or LL_STM32_FAMILY_L4, or open ll_flash_store with your own ll_flash_io_t"
#endif

static bool hal_read(void *ctx, uint32_t addr, uint8_t *buf, size_t len)
{
    (void)ctx;
    memcpy(buf, (const void *)(uintptr_t)addr, len);   /* internal flash is memory mapped */
    return true;
}

static bool hal_erase(void *ctx, uint32_t addr)
{
    const ll_stm32_flash_layout_t *l = ctx;
    uint32_t error = 0;
    FLASH_EraseInitTypeDef e;
    memset(&e, 0, sizeof e);
#if defined(LL_STM32_FAMILY_F4)
    e.TypeErase = FLASH_TYPEERASE_SECTORS;
    e.VoltageRange = FLASH_VOLTAGE_RANGE_3;
    e.Sector = addr == l->sector_addr[0] ? l->index[0] : l->index[1];
    e.NbSectors = 1;
#else
    (void)l;
    e.TypeErase = FLASH_TYPEERASE_PAGES;
    e.Banks = FLASH_BANK_1;
    e.Page = (addr - FLASH_BASE) / FLASH_PAGE_SIZE;
    e.NbPages = l->sector_size / FLASH_PAGE_SIZE;
#endif
    HAL_FLASH_Unlock();
    HAL_StatusTypeDef st = HAL_FLASHEx_Erase(&e, &error);
    HAL_FLASH_Lock();
    return st == HAL_OK && error == 0xFFFFFFFFu;
}

static bool hal_program(void *ctx, uint32_t addr, const uint8_t *data, size_t len)
{
    (void)ctx;
    HAL_FLASH_Unlock();
    bool ok = true;
    for (size_t i = 0; ok && i < len; i += UNIT) {
#if defined(LL_STM32_FAMILY_F4)
        uint32_t word;
        memcpy(&word, data + i, sizeof word);
        ok = HAL_FLASH_Program(FLASH_TYPEPROGRAM_WORD, addr + (uint32_t)i, word) == HAL_OK;
#else
        uint64_t dword;
        memcpy(&dword, data + i, sizeof dword);
        ok = HAL_FLASH_Program(FLASH_TYPEPROGRAM_DOUBLEWORD, addr + (uint32_t)i, dword) == HAL_OK;
#endif
    }
    HAL_FLASH_Lock();
    return ok;
}

ll_flash_io_t ll_stm32_flash_io(const ll_stm32_flash_layout_t *layout)
{
    ll_flash_io_t io = {.read = hal_read, .erase = hal_erase, .program = hal_program, .ctx = (void *)layout,
                        .sector_size = layout->sector_size, .program_unit = UNIT};
    io.sector_addr[0] = layout->sector_addr[0];
    io.sector_addr[1] = layout->sector_addr[1];
    return io;
}
