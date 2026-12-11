#pragma once
#define CFG_TUSB_MCU            OPT_MCU_NRF5X
#define CFG_TUSB_OS             OPT_OS_NONE
#define CFG_TUD_ENABLED         1
#define CFG_TUD_MAX_SPEED       OPT_MODE_FULL_SPEED
#define CFG_TUD_ENDPOINT0_SIZE  64
#define CFG_TUD_HID             5
#define CFG_TUD_HID_EP_BUFSIZE  64
#define CFG_TUSB_MEM_ALIGN      __attribute__((aligned(4)))
/* TinyUSB's TU_ASSERT without the breakpoint: it counts the failure and keeps the line (main.c's dm_tu_assert, read
   with CMD_STATS). Its failures are otherwise silent, e.g. a full event queue (usbd.c queue_event) drops an event. */
void dm_tu_assert(unsigned line);
#define DM_TU_ASSERT_2(_cond, _ret) do { if (!(_cond)) { dm_tu_assert(__LINE__); return _ret; } } while (0)
#define DM_TU_ASSERT_1(_cond)       DM_TU_ASSERT_2(_cond, false)
#define TU_ASSERT(...)              _GET_3RD_ARG(__VA_ARGS__, DM_TU_ASSERT_2, DM_TU_ASSERT_1, _dummy)(__VA_ARGS__)
