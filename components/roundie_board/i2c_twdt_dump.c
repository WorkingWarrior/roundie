/* P0 diagnostics: dump the I2C master driver's state from the task watchdog
 * interrupt. The driver's private structure (i2c_private.h) belongs to the
 * pinned ESP-IDF revision this firmware is built with; this file only reads
 * it. It runs in interrupt context: no locks, no ESP_LOGx, only
 * esp_rom_printf and plain memory reads. */

#include "i2c_twdt_dump.h"

#include <stdint.h>

#include "esp_memory_utils.h"
#include "esp_rom_sys.h"
#include "esp_task_wdt.h"
#include "i2c_private.h"
#include "soc/assist_debug_reg.h"
#include "soc/gpio_reg.h"
#include "soc/interrupt_core0_reg.h"
#include "soc/interrupt_core1_reg.h"
#include "soc/interrupts.h"
#include "soc/soc.h"

#define DUMP_OPS 6
#define DUMP_REGISTER_WORDS 40
#define I2C_DATA_REGISTER_WORD 7

/* Defined by roundie_elf when it is linked (the executor stack monitor). */
extern uint32_t roundie_elf_crash_monitor_spurious_count(void) __attribute__((weak));
/* Defined only in the P0 alloca stress build. */
extern uint32_t roundie_p0_alloca_stress_iterations(void) __attribute__((weak));

static i2c_master_bus_handle_t s_bus;
static int s_sda_gpio = -1;
static int s_scl_gpio = -1;

void roundie_i2c_twdt_dump_register(i2c_master_bus_handle_t bus, int sda_gpio, int scl_gpio)
{
    s_sda_gpio = sda_gpio;
    s_scl_gpio = scl_gpio;
    s_bus = bus;
}

static int gpio_level(int gpio)
{
    if (gpio < 0) {
        return -1;
    }
    if (gpio < 32) {
        return (int)((REG_READ(GPIO_IN_REG) >> gpio) & 1U);
    }
    return (int)((REG_READ(GPIO_IN1_REG) >> (gpio - 32)) & 1U);
}

static void dump_operations(const i2c_operation_t *ops)
{
    for (int index = 0; index < DUMP_OPS; index++) {
        const i2c_operation_t *operation = &ops[index];
        if (!esp_ptr_byte_accessible(operation)) {
            esp_rom_printf("I2CDUMP op[%d] at %p not accessible\n", index, operation);
            return;
        }
        esp_rom_printf("I2CDUMP op[%d] cmd=0x%08x data=%p used=%u total=%u\n", index,
                       (unsigned)operation->hw_cmd.val, operation->data,
                       (unsigned)operation->bytes_used, (unsigned)operation->total_bytes);
    }
}

/* Every interrupt source whose level is asserted, with the CPU interrupt
 * it is routed to on each core (the matrix map registers). Shows whether a
 * source routed to CPU1 stays pending while CPU1 makes no progress. */
static void dump_interrupt_sources(void)
{
    const uint32_t status_registers[4] = {
        INTERRUPT_CORE1_INTR_STATUS_0_REG,
        INTERRUPT_CORE1_INTR_STATUS_1_REG,
        INTERRUPT_CORE1_INTR_STATUS_2_REG,
        INTERRUPT_CORE1_INTR_STATUS_3_REG,
    };
    for (int word = 0; word < 4; word++) {
        uint32_t status = REG_READ(status_registers[word]);
        esp_rom_printf("I2CDUMP intsrc[%d]=%08x\n", word, (unsigned)status);
        for (int bit = 0; bit < 32; bit++) {
            int source = word * 32 + bit;
            if (source >= ETS_MAX_INTR_SOURCE) {
                break;
            }
            if ((status & (1U << bit)) != 0) {
                uint32_t map0 = REG_READ(INTERRUPT_CORE0_MAC_INTR_MAP_REG + 4 * source);
                uint32_t map1 = REG_READ(INTERRUPT_CORE1_MAC_INTR_MAP_REG + 4 * source);
                esp_rom_printf("I2CDUMP source %d pending map0=%u map1=%u\n", source, (unsigned)map0, (unsigned)map1);
            }
        }
    }
}

/* CPU1 assist-debug SP monitor (components/roundie_elf/idf/executor_stack.c):
 * its configuration, the PC it latched last, and how fast its non-executor
 * hits are counted while CPU1 makes no progress. */
static void dump_sp_monitor(void)
{
    esp_rom_printf("I2CDUMP spmon ena=%08x rls=%08x raw=%08x min=%08x max=%08x pc=%08x\n",
                   (unsigned)REG_READ(ASSIST_DEBUG_CORE_1_INTERRUPT_ENA_REG),
                   (unsigned)REG_READ(ASSIST_DEBUG_CORE_1_INTERRUPT_RLS_REG),
                   (unsigned)REG_READ(ASSIST_DEBUG_CORE_1_INTERRUPT_RAW_REG),
                   (unsigned)REG_READ(ASSIST_DEBUG_CORE_1_SP_MIN_REG),
                   (unsigned)REG_READ(ASSIST_DEBUG_CORE_1_SP_MAX_REG),
                   (unsigned)REG_READ(ASSIST_DEBUG_CORE_1_SP_PC_REG));
    if (roundie_elf_crash_monitor_spurious_count != NULL) {
        uint32_t before = roundie_elf_crash_monitor_spurious_count();
        uint32_t pc_before = REG_READ(ASSIST_DEBUG_CORE_1_SP_PC_REG);
        esp_rom_delay_us(1000);
        uint32_t after = roundie_elf_crash_monitor_spurious_count();
        esp_rom_printf("I2CDUMP spmon spurious=%u +%u/1ms pc=%08x->%08x\n", (unsigned)before,
                       (unsigned)(after - before), (unsigned)pc_before,
                       (unsigned)REG_READ(ASSIST_DEBUG_CORE_1_SP_PC_REG));
    }
}

void esp_task_wdt_isr_user_handler(void)
{
    if (roundie_p0_alloca_stress_iterations != NULL) {
        esp_rom_printf("I2CDUMP stress iterations=%u\n", (unsigned)roundie_p0_alloca_stress_iterations());
    }
    dump_sp_monitor();
    dump_interrupt_sources();
    i2c_master_bus_handle_t bus = s_bus;
    if (bus == NULL || !esp_ptr_byte_accessible(bus)) {
        return;
    }
    esp_rom_printf("I2CDUMP bus=%p status=%d event=%d cmd_idx=%d rx_cnt=%d trans_idx=%u\n", bus,
                   (int)bus->status, (int)bus->event, bus->cmd_idx, bus->rx_cnt, (unsigned)bus->trans_idx);
    esp_rom_printf("I2CDUMP addr=0x%x ops=%p cmd_count=%u contains_read=%d read_buf_pos=%u "
                   "read_len_static=%u w_r_size=%u trans_done=%d async=%d\n",
                   (unsigned)bus->i2c_trans.device_address, bus->i2c_trans.ops,
                   (unsigned)bus->i2c_trans.cmd_count, (int)bus->contains_read,
                   (unsigned)bus->read_buf_pos, (unsigned)bus->read_len_static, (unsigned)bus->w_r_size,
                   (int)bus->trans_done, (int)bus->async_trans);
    esp_rom_printf("I2CDUMP SDA=%d SCL=%d\n", gpio_level(s_sda_gpio), gpio_level(s_scl_gpio));
    if (bus->i2c_trans.ops != NULL) {
        dump_operations(bus->i2c_trans.ops);
    }
    if (bus->base != NULL && esp_ptr_byte_accessible(bus->base)) {
        const volatile uint32_t *registers = (const volatile uint32_t *)bus->base->hal.dev;
        /* Word 7 (offset 0x1C) is the FIFO data register: reading it pops the
         * RX FIFO, so it is printed as 0 and never read. */
        for (int row = 0; row < DUMP_REGISTER_WORDS; row += 8) {
            uint32_t words[8];
            for (int column = 0; column < 8; column++) {
                int word = row + column;
                if (word == I2C_DATA_REGISTER_WORD) {
                    words[column] = 0;
                } else {
                    words[column] = registers[word];
                }
            }
            esp_rom_printf("I2CDUMP reg+0x%02x %08x %08x %08x %08x %08x %08x %08x %08x\n", row * 4,
                           (unsigned)words[0], (unsigned)words[1], (unsigned)words[2], (unsigned)words[3],
                           (unsigned)words[4], (unsigned)words[5], (unsigned)words[6], (unsigned)words[7]);
        }
    }
}
