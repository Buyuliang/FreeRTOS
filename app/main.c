#include "FreeRTOS.h"
#include "task.h"

#include "board.h"
#include "uart0.h"

#if defined(WIFI_AP_LINK)
#include "wifi_ap.h"
#elif defined(WIFI_STA_LINK)
#include "wifi_station.h"
#elif defined(WIFI_RX_PROBE)
#include "wifi_rx_probe.h"
#else
enum { APP_STACK_WORDS = 512 };

typedef struct {
    const char *label;
    TickType_t period;
} periodic_task_t;

static StackType_t stack_a[APP_STACK_WORDS];
static StackType_t stack_b[APP_STACK_WORDS];
static StaticTask_t task_a;
static StaticTask_t task_b;
#endif

static void put_uint(uint32_t value)
{
    char digits[11];
    char *first = &digits[sizeof(digits) - 1];
    *first = '\0';
    do {
        *--first = '0' + value % 10u;
        value /= 10u;
    } while (value);
    uart0_puts(first);
}

#if !defined(WIFI_RX_PROBE) && !defined(WIFI_STA_LINK) && !defined(WIFI_AP_LINK)
static void periodic_task(void *arg)
{
    const periodic_task_t *task = arg;
    uint32_t count = 0;

    for (;;) {
        vTaskSuspendAll();
        uart0_puts(task->label);
        put_uint(count++);
        uart0_puts("\r\n");
        (void)xTaskResumeAll();
        vTaskDelay(task->period);
    }
}
#endif

void vAssertCalled(const char *file, int line)
{
    (void)portDISABLE_INTERRUPTS();
    uart0_puts("assert ");
    uart0_puts(file);
    uart0_puts(":");
    put_uint((uint32_t)line);
    uart0_puts("\r\n");
    for (;;) {}
}

void vApplicationStackOverflowHook(TaskHandle_t task, char *name)
{
    (void)task;
    uart0_puts("stack overflow ");
    uart0_puts(name);
    uart0_puts("\r\n");
    for (;;) {}
}

int main(void)
{
    board_init();
    uart0_puts("\r\nESP32-S3 FreeRTOS " tskKERNEL_VERSION_NUMBER " (call0)\r\n");
    uart0_puts("CPU clock ");
    put_uint(board_cpu_hz());
    uart0_puts(" Hz\r\n");

#if defined(WIFI_AP_LINK)
    wifi_ap_create();
#elif defined(WIFI_STA_LINK)
    wifi_station_create();
#elif defined(WIFI_RX_PROBE)
    wifi_rx_probe_create();
#else
    static periodic_task_t demo_a = {"[A] tick ", pdMS_TO_TICKS(500)};
    static periodic_task_t demo_b = {"[B] tick ", pdMS_TO_TICKS(800)};
    TaskHandle_t handle_a = xTaskCreateStatic(periodic_task, "A", APP_STACK_WORDS,
                                               &demo_a, 2, stack_a, &task_a);
    TaskHandle_t handle_b = xTaskCreateStatic(periodic_task, "B", APP_STACK_WORDS,
                                               &demo_b, 1, stack_b, &task_b);
    configASSERT(handle_a != NULL && handle_b != NULL);
#endif
    vTaskStartScheduler();
    configASSERT(0);
    return 0;
}
