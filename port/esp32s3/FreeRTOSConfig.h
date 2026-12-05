#ifndef FREERTOS_CONFIG_H
#define FREERTOS_CONFIG_H

#define configUSE_PREEMPTION             1
#define configUSE_TIME_SLICING           1
#define configUSE_IDLE_HOOK              0
#define configUSE_TICK_HOOK              0
#if defined(WIFI_AP_LINK) || defined(WIFI_RATE_TEST)
#define configTICK_RATE_HZ               1000u
#else
#define configTICK_RATE_HZ               100u
#endif
#define configMAX_PRIORITIES             3
#define configMINIMAL_STACK_SIZE         512u
#define configMAX_TASK_NAME_LEN          8
#define configUSE_16_BIT_TICKS           0

#define configSUPPORT_STATIC_ALLOCATION  1
#define configSUPPORT_DYNAMIC_ALLOCATION 0
#define configKERNEL_PROVIDED_STATIC_MEMORY 1
#define configCHECK_FOR_STACK_OVERFLOW   1

#define configUSE_TASK_NOTIFICATIONS     0
#define configUSE_TIMERS                 0
#define configUSE_CO_ROUTINES            0
#define INCLUDE_vTaskDelay               1

void vAssertCalled(const char *file, int line);
#define configASSERT(condition) do { \
    if (!(condition)) {               \
        vAssertCalled(__FILE__, __LINE__); \
    }                                 \
} while (0)

#endif
