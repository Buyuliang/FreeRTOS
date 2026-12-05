/* Minimal Xtensa call0 FreeRTOS port for ESP32-S3 (single core, bare metal) */
#include "FreeRTOS.h"
#include "task.h"
#include "board.h"
#include "portctx.h"

extern void vPortStartFirstTask( void );
extern char _vecbase[];

enum {
    TICK_INTERRUPT = 1u << 6,
    YIELD_INTERRUPT = 1u << 7,
};

static uint32_t tick_cycles;
static uint32_t next_tick;

/* ---- special-register helpers ---- */
static inline uint32_t xt_ccount( void )       { uint32_t r; __asm__ volatile ( "rsr.ccount %0" : "=a"(r) ); return r; }
static inline void     xt_ccompare0( uint32_t v){ __asm__ volatile ( "wsr.ccompare0 %0; rsync" :: "a"(v) ); }
static inline uint32_t xt_interrupt( void )    { uint32_t r; __asm__ volatile ( "rsr.interrupt %0" : "=a"(r) ); return r; }
static inline uint32_t xt_intenable( void )    { uint32_t r; __asm__ volatile ( "rsr.intenable %0" : "=a"(r) ); return r; }
static inline void     xt_wsr_intenable(uint32_t v){ __asm__ volatile ( "wsr.intenable %0" :: "a"(v) ); }
static inline void     xt_intclear( uint32_t v){ __asm__ volatile ( "wsr.intclear %0" :: "a"(v) ); }
static inline void     xt_wsr_vecbase(uint32_t v){ __asm__ volatile ( "wsr.vecbase %0; rsync" :: "a"(v) : "memory" ); }

static void vPortTaskExit( void )
{
    configASSERT( 0 );
}

/* ---- stack setup for a new task (call0: 1st arg in a2) ---- */
StackType_t *pxPortInitialiseStack( StackType_t *pxTopOfStack, TaskFunction_t pxCode, void *pvParameters )
{
    uintptr_t top = ( ( uintptr_t ) pxTopOfStack ) & ~( ( uintptr_t ) 0xF );
    top -= XT_CTX_SIZE;
    uint32_t *f = ( uint32_t * ) top;
    for( unsigned i = 0; i < XT_CTX_SIZE / 4; i++ ) f[ i ] = 0;
    f[ XT_CTX_PC / 4 ] = ( uint32_t ) pxCode;
    f[ XT_CTX_PS / 4 ] = 0x10;                     /* EXCM=1 -> rfe -> PS=0 */
    f[ XT_CTX_A0 / 4 ] = ( uint32_t ) vPortTaskExit;
    f[ XT_CTX_A2 / 4 ] = ( uint32_t ) pvParameters;
    return ( StackType_t * ) f;
}

void port_update_tick_clock(void)
{
    tick_cycles = board_cpu_hz() / configTICK_RATE_HZ;
    configASSERT( tick_cycles != 0 );
    next_tick = xt_ccount() + tick_cycles;
    xt_ccompare0( next_tick );
}

BaseType_t xPortStartScheduler( void )
{
    ( void ) portDISABLE_INTERRUPTS();
    xt_wsr_vecbase( ( uint32_t ) _vecbase );
    port_update_tick_clock();
    xt_wsr_intenable( TICK_INTERRUPT | YIELD_INTERRUPT );
    vPortStartFirstTask();
    return pdFALSE;
}

void vPortEndScheduler( void ) { }

/* ---- called from _xt_exc with interrupts masked (PS.EXCM=1) ---- */
void vPortIntDispatch( void )
{
    uint32_t pend = xt_interrupt() & xt_intenable();
    BaseType_t switch_required = pdFALSE;
    if( pend & TICK_INTERRUPT )
    {
        /* Keep the tick on its original phase when an interrupt is delayed. */
        do {
            next_tick += tick_cycles;
            xt_ccompare0( next_tick );
            if( xTaskIncrementTick() != pdFALSE )
            {
                switch_required = pdTRUE;
            }
        } while( ( int32_t ) ( xt_ccount() - next_tick ) >= 0 );
    }
    if( pend & YIELD_INTERRUPT )
    {
        xt_intclear( YIELD_INTERRUPT );
        switch_required = pdTRUE;
    }
    if( switch_required != pdFALSE )
    {
        vTaskSwitchContext();
    }
}

/* ---- critical sections ---- */
static volatile uint32_t uxCriticalNesting = 0;
static uint32_t uxSavedPs = 0;

void vPortEnterCritical( void )
{
    uint32_t m = portDISABLE_INTERRUPTS();
    if( uxCriticalNesting == 0 ) uxSavedPs = m;
    uxCriticalNesting++;
}
void vPortExitCritical( void )
{
    if( uxCriticalNesting > 0 )
    {
        uxCriticalNesting--;
        if( uxCriticalNesting == 0 ) vPortClearInterruptMask( uxSavedPs );
    }
}
