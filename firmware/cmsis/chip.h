#ifndef APPCORE_CHIP_H
#define APPCORE_CHIP_H

#if defined(STM32H743xx)
#include "stm32h743xx.h"
#ifndef IWDG
#define IWDG IWDG1
#endif
#ifndef BKPSRAM_BASE
#define BKPSRAM_BASE D3_BKPSRAM_BASE
#endif
#else
#include "stm32f4xx.h"
#endif

#endif
