/**
 * ZuluSCSI™ - Copyright (c) 2022-2025 Rabbit Hole Computing™
 *
 * ZuluSCSI™ firmware is licensed under the GPL version 3 or any later version.
 *
 * https://www.gnu.org/licenses/gpl-3.0.html
 * ----
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
**/

#include "ui.h"

#include "ZuluSCSI_platform.h"
#include "ZuluSCSI_log.h"
#include <SdFat.h>
#include <sdio.h>
#include <scsi.h>
#include <assert.h>
#include <hardware/gpio.h>
#include <hardware/pio.h>
#include <hardware/uart.h>
#include <hardware/i2c.h>
#include <hardware/pll.h>
#include <hardware/clocks.h>
#include <hardware/vreg.h>
#include <hardware/spi.h>
#include <hardware/adc.h>
#include <hardware/pwm.h>
#include <hardware/flash.h>
#include <hardware/structs/xip_ctrl.h>
#include <hardware/structs/usb.h>
#include <hardware/sync.h>
#include "scsi_accel_target.h"
#include "custom_timings.h"
#include <ZuluSCSI_settings.h>
#include "ZuluSCSI_usb_console_media.h"
#include "ZuluSCSI_usb_console_device.h"
#include "ZuluSCSI_usb_console_erase.h"
#include "ZuluSCSI_sd_trimcheck.h"
#ifdef ZULUCONTROL_FIRMWARE 
#include <ZuluSCSI_WebUI.h>
#include <ZuluSCSI_WebUI_I2CServer.h>
#endif

#ifdef ZULUSCSI_MCU_RP23XX
# include <hardware/structs/scb.h>
#endif

#ifdef SD_USE_RP2350_SDIO
#include <sdio_rp2350.h>
#include <minIni.h>
#include <strings.h>
#else
#include <sdio.h>
#endif

#ifndef PIO_FRAMEWORK_ARDUINO_NO_USB
# include <SerialUSB.h>
# include <USB.h>
#endif

#include <pico/multicore.h>

#ifdef ZULUSCSI_NETWORK
extern "C" {
#  include <pico/cyw43_arch.h>
}
#  ifdef ZULUSCSI_RM2
#    include <pico/cyw43_driver.h>
#  endif
#endif // ZULUSCSI_NETWORK

#ifdef PLATFORM_MASS_STORAGE
#include "ZuluSCSI_platform_msc.h"
#endif

#ifdef ENABLE_AUDIO_OUTPUT_SPDIF
#  include "audio_spdif.h"
#elif defined(ENABLE_AUDIO_OUTPUT_I2S)
#  include "audio_i2s.h"
#endif // ENABLE_AUDIO_OUTPUT_SPDIF

extern bool g_rawdrive_active;
extern bool g_log_to_sd;
uint32_t g_i2c_bus_speed = 0;

extern "C" {
#include "timings_RP2MCU.h"
extern bool g_rebooting;
static bool g_uf2_mode = false;
const char *g_platform_name = PLATFORM_NAME;
bool g_scsi_initiator = false;
static uint32_t g_flash_chip_size = 0;
static bool g_uart_initialized = false;
static bool g_led_blinking = false;
static bool g_led_state = false;
static uint8_t g_console_buttons = 0;
static uint8_t g_enabled_eject_buttons = 0;
static uint8_t g_enabled_cow_buttons = 0;
static uint8_t g_cow_button_state = 0;
bool g_log_lock = false;
bool g_i2c_claimed = false;
#ifdef ZULUSCSI_WIDE
static bool g_is_sca = false;
#endif

static struct {
    uint32_t slice;
    uint32_t chan;
    uint16_t level_off;
    uint16_t breath_level;
    bool breathing;
    uint32_t period;
} g_led_pwm = {0};

typedef enum
{
    USB_INPUT_NONE,
    USB_INPUT_EXIT_MSC,
    USB_INPUT_REBOOT_MSC,
    USB_INPUT_REBOOT_IMAGES_MSC,
    USB_INPUT_REBOOT_UF2,
    USB_INPUT_REBOOT,
    USB_INPUT_TOGGLE_DEBUG,
    USB_INPUT_LOG_TO_SD,
    USB_INPUT_BUTTON_1,
    USB_INPUT_BUTTON_2,
    USB_INPUT_BUTTON_3,
    USB_INPUT_BUTTON_4,
    USB_INPUT_MEDIA_SUBMENU,
    USB_INPUT_ERASE_SD_CARD,
    USB_INPUT_SD_TRIMCHECK,
    USB_INPUT_DEVICE_SUBMENU
}
usb_input_type_t;

typedef enum 
{
    MENU_CONTEXT_TARGET_MAIN,
    MENU_CONTEXT_TARGET_MSC
}
menu_context_t;

static int32_t usb_log_poll();

#ifdef PLATFORM_AUTH_CHECK_ENABLE
#include <compact_ed25519.h>
static void platform_auth_check();
#endif

/***************/
/* GPIO init   */
/***************/

// Helper function to configure whole GPIO in one line
static void gpio_conf(uint gpio, gpio_function_t fn, bool pullup, bool pulldown, bool output, bool initial_state, bool fast_slew)
{
    gpio_put(gpio, initial_state);
    gpio_set_dir(gpio, output);
    gpio_set_pulls(gpio, pullup, pulldown);
    gpio_set_function(gpio, fn);

    if (fast_slew)
    {
        pads_bank0_hw->io[gpio] |= PADS_BANK0_GPIO0_SLEWFAST_BITS;

#ifdef FAST_IO_DRIVE_STRENGTH
        gpio_set_drive_strength(gpio, FAST_IO_DRIVE_STRENGTH);
#endif

#ifdef FAST_IO_DRIVE_STRENGTH
        gpio_set_drive_strength(gpio, FAST_IO_DRIVE_STRENGTH);
#endif
    }
}

// I2C runs from clk_sys, and i2c_set_baudrate() computes its SCL dividers from
// the clock at the time it is called. Read the baud rate of each enabled I2C
// before reclocking, so it can be set again for the new clock afterwards.
static void reclock_save_i2c_baudrates(uint32_t baud[NUM_I2CS])
{
    uint32_t sys_hz = clock_get_hz(clk_sys);
    for (uint i = 0; i < NUM_I2CS; i++)
    {
        i2c_hw_t *hw = i2c_get_hw(I2C_INSTANCE(i));
        uint32_t period = hw->fs_scl_hcnt + hw->fs_scl_lcnt;
        baud[i] = 0;
        if ((hw->enable & I2C_IC_ENABLE_ENABLE_BITS) && period > 0)
        {
            // Let a transfer in progress finish before the clock changes
            absolute_time_t timeout = make_timeout_time_ms(10);
            while ((hw->status & I2C_IC_STATUS_ACTIVITY_BITS) && !time_reached(timeout))
            {
            }
            baud[i] = (sys_hz + period / 2) / period;
        }
    }
}

static void reclock_restore_i2c_baudrates(const uint32_t baud[NUM_I2CS])
{
    for (uint i = 0; i < NUM_I2CS; i++)
    {
        if (baud[i] != 0)
        {
            i2c_set_baudrate(I2C_INSTANCE(i), baud[i]);
        }
    }
}

static void reclock() {
    // ensure UART is fully drained before we mess up its clock
    if (uart_is_enabled(uart0))
        uart_tx_wait_blocking(uart0);
    uint32_t i2c_baud[NUM_I2CS];
    reclock_save_i2c_baudrates(i2c_baud);
    // switch clk_sys and clk_peri to pll_usb
    // see code in 2.15.6.1 of the datasheet for useful comments
    clock_configure(clk_sys,
            CLOCKS_CLK_SYS_CTRL_SRC_VALUE_CLKSRC_CLK_SYS_AUX,
            CLOCKS_CLK_SYS_CTRL_AUXSRC_VALUE_CLKSRC_PLL_USB,
            48 * MHZ,
            48 * MHZ);
    clock_configure(clk_peri,
            0,
            CLOCKS_CLK_PERI_CTRL_AUXSRC_VALUE_CLKSRC_PLL_USB,
            48 * MHZ,
            48 * MHZ);
#ifdef ZULUSCSI_MCU_RP23XX
    // Clocks above 252 MHz need a raised core voltage.
    // Raise it before speeding up, and only lower it after slowing down.
    bool overclocked = g_zuluscsi_timings->clk_hz > 252000000;
    if (overclocked)
    {
        vreg_set_voltage(VREG_VOLTAGE_1_20);
        busy_wait_us(10000);
    }
#endif
    // reset PLL
    pll_init(pll_sys,
        g_zuluscsi_timings->pll.refdiv,
        g_zuluscsi_timings->pll.vco_freq,
        g_zuluscsi_timings->pll.post_div1,
        g_zuluscsi_timings->pll.post_div2);

    // switch clocks back to pll_sys
    clock_configure(clk_sys,
            CLOCKS_CLK_SYS_CTRL_SRC_VALUE_CLKSRC_CLK_SYS_AUX,
            CLOCKS_CLK_SYS_CTRL_AUXSRC_VALUE_CLKSRC_PLL_SYS,
            g_zuluscsi_timings->clk_hz,
            g_zuluscsi_timings->clk_hz);
    clock_configure(clk_peri,
            0,
            CLOCKS_CLK_PERI_CTRL_AUXSRC_VALUE_CLKSRC_PLL_SYS,
            g_zuluscsi_timings->clk_hz,
            g_zuluscsi_timings->clk_hz);
#ifdef ZULUSCSI_MCU_RP23XX
    if (!overclocked)
        vreg_set_voltage(VREG_VOLTAGE_DEFAULT);
#endif
    // reset UART for the new clock speed
    if (uart_is_enabled(uart0))
        uart_init(uart0, 1000000);
    reclock_restore_i2c_baudrates(i2c_baud);
}

uint32_t platform_sys_clock_in_hz()
{
    return clock_get_hz(clk_sys);
}

bool platform_reclock(zuluscsi_speed_grade_t speed_grade)
{
    CustomTimings ct;
    bool do_reclock = false;
    if (speed_grade != SPEED_GRADE_DEFAULT)
    {
        if (speed_grade == SPEED_GRADE_CUSTOM)
        {
            if (ct.use_custom_timings())
            {

                logmsg("Using custom timings found in \"", CUSTOM_TIMINGS_FILE, "\" for reclocking");
                ct.set_timings_from_file();
                do_reclock = true;
            }
            else
            {
                logmsg("Custom timings file, \"", CUSTOM_TIMINGS_FILE, "\" not found or disabled");
            }
        }
        else if (set_timings(speed_grade))
            do_reclock = true;

        if (do_reclock)
        {
#ifdef  ENABLE_AUDIO_OUTPUT
            if (g_zuluscsi_timings->audio.audio_clocked)
                logmsg("Reclocking with these settings are compatible with CD audio playback");
            else
                logmsg("Reclocking with these settings may cause audio playback to be too fast or slow ");
#endif
            logmsg("Initial Clock set to ", (int) platform_sys_clock_in_hz(), "Hz");
            logmsg("Reclocking the MCU to ",(int) g_zuluscsi_timings->clk_hz, "Hz");
#ifndef SD_USE_RP2350_SDIO
            logmsg("Setting the SDIO clock to ", (int)((g_zuluscsi_timings->clk_hz / g_zuluscsi_timings->sdio.clk_div_pio + (5 * MHZ / 10)) / MHZ) , "MHz");
#endif
            usb_log_poll();
            reclock();
            logmsg("After reclocking, system reports clock set to ", (int) platform_sys_clock_in_hz(), "Hz");
        }
    }
    else
        logmsg("Speed grade is set to default, reclocking skipped");

    return do_reclock;
}

// reads the mode from the scratch0 location and then clears it, keeping the set value for later calls 
mass_storage_mode platform_rebooted_into_mass_storage()
{
    static mass_storage_mode mode = MASS_STORAGE_MODE_NONE;
    if (mode != MASS_STORAGE_MODE_NONE)
        return mode;
    volatile uint32_t* scratch0 = (uint32_t *)(WATCHDOG_BASE + WATCHDOG_SCRATCH0_OFFSET);
    if ((*scratch0 & REBOOT_PURPOSE_MASK) == REBOOT_INTO_MASS_STORAGE_MAGIC_NUM)
    {
        mode = MASS_STORAGE_MODE_SD;
    }
    else if ((*scratch0 & REBOOT_PURPOSE_MASK) == REBOOT_INTO_MASS_STORAGE_IMAGES_MAGIC_NUM)
    {
        mode = MASS_STORAGE_MODE_IMAGES;
    }   
    *scratch0 = 0;
    return mode;
}

#ifdef HAS_DIP_SWITCHES
enum pin_setup_state_t  {SETUP_FALSE, SETUP_TRUE, SETUP_UNDETERMINED};
static pin_setup_state_t read_setup_ack_pin()
{
    /* Revision 2022d of the RP2040 hardware has problems reading initiator DIP switch setting.
     * The 74LVT245 hold current is keeping the GPIO_ACK state too strongly.
     * Detect this condition by toggling the pin up and down and seeing if it sticks.
     *
     * Revision 2023b and 2023c of the Pico boards have issues reading TERM and DEBUG DIP switch
     * settings. GPIO_ACK is externally pulled down to ground for later revisions.
     * If the state is detected as undetermined then the board is the 2023b or 2023c revision.
     */

    // Strong output high, then pulldown
    //        pin             function       pup   pdown   out    state  fast
    gpio_conf(SCSI_IN_ACK,  GPIO_FUNC_SIO, false, false, true,  true,  false);
    gpio_conf(SCSI_IN_ACK,  GPIO_FUNC_SIO, false, true,  false, true,  false);
    delay(1);
    bool ack_state1 = gpio_get(SCSI_IN_ACK);

    // Strong output low, then pullup
    //        pin             function       pup   pdown   out    state  fast
    gpio_conf(SCSI_IN_ACK,  GPIO_FUNC_SIO, false, false, true,  false, false);
    gpio_conf(SCSI_IN_ACK,  GPIO_FUNC_SIO, true,  false, false, false, false);
    delay(1);
    bool ack_state2 = gpio_get(SCSI_IN_ACK);

    if (ack_state1 == ack_state2)
    {
        // Ok, was able to read the state directly
        return !ack_state1 ? SETUP_TRUE : SETUP_FALSE;
    }

    // Enable OUT_BSY for a short time.
    // If in target mode, this will force GPIO_ACK high.
    gpio_put(SCSI_OUT_BSY, 0);
    delay_100ns();
    gpio_put(SCSI_OUT_BSY, 1);

    return SETUP_UNDETERMINED;
}
#endif

// Allows execution on Core1 via function pointers. Each function can take
// no parameters and should return nothing, operating via side-effects only.
mutex g_core1_mutex;
__attribute__((section(".time_critical.core1_handler")))
static void core1_handler() {
#ifdef ZULUSCSI_MCU_RP23XX
    // Set stack overflow limit for the second core, with space reserved for exception entry
    extern uint32_t __StackOneBottom; // From rp23xx-template.ld
    __asm__("msr msplim, %0": : "r"((uint32_t)&__StackOneBottom + 32) : "memory");
#endif
    while (1) {
        void (*function)() = (void (*)()) multicore_fifo_pop_blocking();

        mutex_enter_blocking(&g_core1_mutex);
        (*function)();
        mutex_exit(&g_core1_mutex);
    }
}

#ifdef ZULUSCSI_MCU_RP23XX
static void __no_inline_not_in_flash_func(set_flash_clock)()
{
    // Ensure that high performance 4-bit flash mode is used for code fetches.
    // This is normally the default but if coming through rom_chain_image() the
    // flash may be in 1-bit mode after flash_do_cmd() call.
    // See https://github.com/raspberrypi/pico-bootrom-rp2350/issues/10
    //
    // Flash clock divider 3 gives 50 MHz clock for 150 MHz, and 83 for 250 MHz.
    // The W25Q16JV maximum is 133 MHz.
    //
    // In practice most of the code is in cache or RAM, so the performance effect
    // of higher clocks is not huge.
    uint32_t saved_interrupts = save_and_disable_interrupts();
    rom_flash_exit_xip();
    rom_flash_select_xip_read_mode(BOOTROM_XIP_MODE_EBH_QUAD, 3);
    restore_interrupts(saved_interrupts);
}
#endif


#ifdef ZULUSCSI_BLASTER
enum board_variant_t
{
    BOARD_VARIANT_UNKNOWN = -1,
    BOARD_VARIANT_NORMAL = 0,
    BOARD_VARIANT_LITE,
};


// Some boards pull down or pull up a GPIO to differentiate a board variants.
// The variant may have signals that are on different GPIOs or different features.
static board_variant_t platform_get_board_variant()
{
    static board_variant_t s_variant = BOARD_VARIANT_UNKNOWN;
    if (s_variant != BOARD_VARIANT_UNKNOWN)
        return s_variant;
    // If the pull up stays ground, device is a Blaster Lite board
    gpio_put(GPIO_VARIANT_DETECT, true);
    gpio_set_function(GPIO_VARIANT_DETECT, GPIO_FUNC_SIO);
    gpio_set_pulls(GPIO_VARIANT_DETECT, true, false);
    gpio_set_dir(GPIO_VARIANT_DETECT, false);
    // Let pull up charge
    delayMicroseconds(10);
    bool is_lite = gpio_get(GPIO_VARIANT_DETECT) == VARIANT_DETECT_VALUE_LITE;
    gpio_set_pulls(GPIO_VARIANT_DETECT, false, false);
    if (is_lite)
        s_variant = BOARD_VARIANT_LITE;
    else
        s_variant = BOARD_VARIANT_NORMAL;
    return s_variant;
}
#else
enum board_variant_t
{
    BOARD_VARIANT_UNKNOWN = -1,
    BOARD_VARIANT_NORMAL = 0,
};
static board_variant_t platform_get_board_variant()
{
    return BOARD_VARIANT_NORMAL;
}
#endif


#ifdef ZULUSCSI_BLASTER
static int platform_get_led_pin(bool skip_test = false)
{

    if (skip_test)
    {
        return LED_PIN;
    }

    // Workaround for LED pin connection issue on PCB revision 2026c.
    // The normal LED pin GPIO33 is shorted to GND, and LED is connected to GPIO5 instead.
    // Use a short pulse at low drive strength to detect the misconnection.
    // GPIO pull-up itself is too weak to overcome 74LVTH125 hold current.
    int led_pin = LED_PIN;
    gpio_put(led_pin, false);
    gpio_set_function(led_pin, GPIO_FUNC_SIO);
    gpio_set_pulls(led_pin, true, false);
    gpio_set_drive_strength(led_pin, GPIO_DRIVE_STRENGTH_2MA);
    gpio_set_dir(led_pin, true);

    gpio_put(led_pin, true);
    delayMicroseconds(10);
    bool state = gpio_get(led_pin);
    gpio_put(led_pin, false);

    if (state)
    {
        // Normal LED pin works
        gpio_set_drive_strength(led_pin, GPIO_DRIVE_STRENGTH_8MA);
        return led_pin;
    }
    else
    {
        // Normal LED pin is shorted to GND
        // Use alternate LED pin, disable main pin
        gpio_set_dir(led_pin, false);
        gpio_set_oeover(led_pin, GPIO_OVERRIDE_LOW);

        gpio_set_drive_strength(LED_PIN_ALTERNATE, GPIO_DRIVE_STRENGTH_8MA);
        return LED_PIN_ALTERNATE;
    }
}
#else
static int platform_get_led_pin()
{
    return LED_PIN;
}
#endif

void platform_init()
{
    // Make sure second core is stopped
    multicore_reset_core1();

#ifdef ZULUSCSI_MCU_RP23XX
    // Set stack overflow limit, with space reserved for exception entry
    extern uint32_t __StackBottom; // From rp23xx-template.ld
    __asm__("msr msplim, %0": : "r"((uint32_t)&__StackBottom + 32) : "memory");
#endif

    pio_clear_instruction_memory(pio0);
    pio_clear_instruction_memory(pio1);

    /* First configure the pins that affect external buffer directions.
     * RP2040 defaults to pulldowns, while these pins have external pull-ups.
     */
#ifdef SCSI_DATA_DIR_ACTIVE_HIGH
    bool data_dir_state = false;
#else
    bool data_dir_state = true;
#endif

#if defined(ZULUSCSI_WIDE) && defined(GPIO_SCA_TEST)
    gpio_conf(GPIO_SCA_TEST, GPIO_FUNC_SIO, false, false, false, false, false);
    g_is_sca = !gpio_get(GPIO_SCA_TEST);

#endif

    //        pin             function       pup   pdown  out   state           fast
    gpio_conf(SCSI_DATA_DIR,  GPIO_FUNC_SIO, false,false, true, data_dir_state, true);
    gpio_conf(SCSI_OUT_RST,   GPIO_FUNC_SIO, false,false, true, true,           true);
    gpio_conf(SCSI_OUT_BSY,   GPIO_FUNC_SIO, false,false, true, true,           true);
    gpio_conf(SCSI_OUT_SEL,   GPIO_FUNC_SIO, false,false, true, true,           true);

    /* Check dip switch settings */
#ifdef HAS_DIP_SWITCHES
    gpio_conf(DIP_INITIATOR,  GPIO_FUNC_SIO, false, false, false, false, false);
    gpio_conf(DIP_DBGLOG,     GPIO_FUNC_SIO, false, false, false, false, false);
    gpio_conf(DIP_TERM,       GPIO_FUNC_SIO, false, false, false, false, false);

#if defined(ZULUSCSI_BLASTER) 
    gpio_conf(GPIO_INT,       GPIO_FUNC_SIO, true,  false, false, false, false);
#endif
    
#ifdef ZULUSCSI_MCU_RP23XX
    /* RP2350-E9 errata workaround for excessive input pin leakage */
    gpio_set_input_enabled(DIP_INITIATOR, false);
    gpio_set_input_enabled(DIP_DBGLOG, false);
    gpio_set_input_enabled(DIP_TERM, false);

#if defined(ZULUSCSI_BLASTER) 
    gpio_set_input_enabled(GPIO_INT, false);
#endif

    delay(10);
    gpio_set_input_enabled(DIP_INITIATOR, true);
    gpio_set_input_enabled(DIP_DBGLOG, true);
    gpio_set_input_enabled(DIP_TERM, true);

#if defined(ZULUSCSI_BLASTER) 
    gpio_set_input_enabled(GPIO_INT, true);
#endif
#endif

    bool working_dip = true;
    bool dbglog = false;
    bool termination = false;
# if defined(ZULUSCSI_PICO) || defined(ZULUSCSI_PICO_2)
    // Initiator dip setting works on all rev 2023b, 2023c, and newer rev Pico boards
    g_scsi_initiator = !gpio_get(DIP_INITIATOR);

    working_dip = SETUP_UNDETERMINED != read_setup_ack_pin();
    if (working_dip)
    {
        dbglog = !gpio_get(DIP_DBGLOG);
        termination = !gpio_get(DIP_TERM);

    }
# elif defined(ZULUSCSI_RP2040)
    pin_setup_state_t dip_state = read_setup_ack_pin();
    if (dip_state == SETUP_UNDETERMINED)
    {
        // This path is used for the few early RP2040 boards assembled with
        // Diodes Incorporated 74LVT245B, which has higher bus hold
        // current.
        working_dip = false;
        g_scsi_initiator = !gpio_get(DIP_INITIATOR); // Read fallback value
    }
    else
    {
        g_scsi_initiator = (SETUP_TRUE == dip_state);
        termination = !gpio_get(DIP_TERM);
    }

    // dbglog DIP switch works in any case, as it does not have bus hold.
    dbglog = !gpio_get(DIP_DBGLOG);
    g_log_debug = dbglog;
# else
    g_scsi_initiator = !gpio_get(DIP_INITIATOR);
    termination = !gpio_get(DIP_TERM);
    dbglog = !gpio_get(DIP_DBGLOG);
    g_log_debug = dbglog;
# endif
#else
    delay(10);
#endif // HAS_DIP_SWITCHES

#ifndef DISABLE_SWO
    /* Initialize logging to SWO pin (UART0) */
    gpio_conf(SWO_PIN,        GPIO_FUNC_UART,false,false, true,  false, true);
    uart_init(uart0, 1000000);
    g_uart_initialized = true;
#endif // DISABLE_SWO

    logmsg("Platform: ", g_platform_name);
    logmsg("FW Version: ", g_log_firmwareversion);

#ifdef HAS_DIP_SWITCHES
    if (working_dip)
    {
        logmsg("DIP switch settings: debug log ", (int)dbglog, ", termination ", (int)termination);
        g_log_debug = dbglog;

        if (termination)
        {
            logmsg("SCSI termination is enabled");
        }
        else
        {
            logmsg("NOTE: SCSI termination is disabled");
        }
    }
    else
    {
        logmsg("SCSI termination is determined by the DIP switch labeled \"TERM\"");

#if defined(ZULUSCSI_PICO) || defined(ZULUSCSI_PICO_2)
        logmsg("Debug logging can only be enabled via INI file \"DEBUG=1\" under [SCSI] in zuluscsi.ini");
        logmsg("-- DEBUG DIP switch setting is ignored on ZuluSCSI Pico FS Rev. 2023b and 2023c boards");
        g_log_debug = false;
#endif

    }
#else
    g_log_debug = false;
    logmsg ("SCSI termination is handled by a hardware jumper");
#endif  // HAS_DIP_SWITCHES

    /* Note: the below notice and attribution is required to be preserved and displayed by
     * copies of this software, in accordance to section 7b of GPLv3 license.
     */
    logmsg("=========================================================================");
    logmsg(" Powered by Raspberry Pi(R), a trademark of Raspberry Pi Ltd");
    logmsg(" ZuluSCSI RPi platform support is developed by Rabbit Hole Computing");
    logmsg(" and provided to you under GNU General Public License version 3.");
    logmsg("=========================================================================");

    // Get flash chip size
    uint8_t cmd_read_jedec_id[4] = {0x9f, 0, 0, 0};
    uint8_t response_jedec[4] = {0};
    uint32_t saved_irq = save_and_disable_interrupts();
    flash_do_cmd(cmd_read_jedec_id, response_jedec, 4);
    restore_interrupts(saved_irq);
    g_flash_chip_size = (1 << response_jedec[3]);
    logmsg("Flash chip size: ", (int)(g_flash_chip_size / 1024), " kB");

#ifdef ZULUSCSI_MCU_RP23XX
    set_flash_clock();
#endif

    // SD card pins
    // Card is used in SDIO mode for main program, and in SPI mode for crash handler & bootloader.
    //        pin             function       pup   pdown  out    state fast
    gpio_conf(SD_SPI_SCK,     GPIO_FUNC_SPI, true, false, true,  true, true);
    gpio_conf(SD_SPI_MOSI,    GPIO_FUNC_SPI, true, false, true,  true, true);
    gpio_conf(SD_SPI_MISO,    GPIO_FUNC_SPI, true, false, false, true, true);
    gpio_conf(SD_SPI_CS,      GPIO_FUNC_SIO, true, false, true,  true, true);
    gpio_conf(SDIO_D1,        GPIO_FUNC_SIO, true, false, false, true, true);
    gpio_conf(SDIO_D2,        GPIO_FUNC_SIO, true, false, false, true, true);


    // LED pin
#ifdef ZULUSCSI_BLASTER
    // Detect Lite
    bool is_lite = platform_get_board_variant() == BOARD_VARIANT_LITE;
    int led_pin = platform_get_led_pin(is_lite);
    if (is_lite)
    {
        logmsg("ZuluSCSI Blaster Ultra Lite variant detected");
    }
#else
    int led_pin = platform_get_led_pin();
#endif
    gpio_conf(led_pin,        GPIO_FUNC_PWM, false,false, true,  false, false);
    g_led_pwm.slice = pwm_gpio_to_slice_num(led_pin);
    g_led_pwm.chan = pwm_gpio_to_channel(led_pin);
    pwm_config led_pwm_config = pwm_get_default_config();
    pwm_config_set_wrap(&led_pwm_config, PLATFORM_LED_PWM_WRAP);
    pwm_set_chan_level(g_led_pwm.slice, g_led_pwm.chan, g_led_pwm.level_off);
    pwm_init(g_led_pwm.slice, &led_pwm_config, true);

#ifdef GPIO_I2C_SDA
    // I2C pins
    //        pin             function       pup   pdown  out    state fast
    gpio_conf(GPIO_I2C_SCL,   GPIO_FUNC_I2C, true,false, false,  true, true);
    gpio_conf(GPIO_I2C_SDA,   GPIO_FUNC_I2C, true,false, false,  true, true);
#endif  // GPIO_I2C_SDA

#ifdef GPIO_USB_POWER
    gpio_conf(GPIO_USB_POWER, GPIO_FUNC_SIO, false, false, false,  false, false);
#endif

#ifdef GPIO_EJECT_BTN
# ifdef GPIO_EJECT_BTN_INTERNAL_PULL_UP
    gpio_conf(GPIO_EJECT_BTN, GPIO_FUNC_SIO,  true,false, false,  false, false);
# else
    gpio_conf(GPIO_EJECT_BTN, GPIO_FUNC_SIO, false,false, false,  false, false);
# endif
#endif


}

// late_init() only runs in main application, SCSI not needed in bootloader
void platform_late_init()
{
#if defined(HAS_DIP_SWITCHES) && defined(PLATFORM_HAS_INITIATOR_MODE)
    if (g_scsi_initiator == true)
    {
        logmsg("*************************************************************************");
        logmsg("     SCSI initiator mode enabled, expecting SCSI disks on the bus        ");
        logmsg("*************************************************************************");
        g_led_pwm.level_off = PLATFORM_LED_PWM_WRAP / PLATFORM_LED_PWM_INITIATOR_DIV;
    }
    else
    {
        logmsg("SCSI target/disk mode selected by DIP switch, acting as a SCSI disk");
    }
#else
    g_scsi_initiator = false;
    logmsg("SCSI target/disk mode, acting as a SCSI disk");
#endif // defined(HAS_DIP_SWITCHES) && defined(PLATFORM_HAS_INITIATOR_MODE)

    /* Initialize SCSI pins to required modes.
     * SCSI pins should be inactive / input at this point.
     */

    // SCSI data bus direction is switched by DATA_DIR signal.
    // Pullups make sure that no glitches occur when switching direction.
    //        pin             function       pup   pdown  out    state fast
    gpio_conf(SCSI_IO_DB0,    GPIO_FUNC_SIO, true, false, false, true, true);
    gpio_conf(SCSI_IO_DB1,    GPIO_FUNC_SIO, true, false, false, true, true);
    gpio_conf(SCSI_IO_DB2,    GPIO_FUNC_SIO, true, false, false, true, true);
    gpio_conf(SCSI_IO_DB3,    GPIO_FUNC_SIO, true, false, false, true, true);
    gpio_conf(SCSI_IO_DB4,    GPIO_FUNC_SIO, true, false, false, true, true);
    gpio_conf(SCSI_IO_DB5,    GPIO_FUNC_SIO, true, false, false, true, true);
    gpio_conf(SCSI_IO_DB6,    GPIO_FUNC_SIO, true, false, false, true, true);
    gpio_conf(SCSI_IO_DB7,    GPIO_FUNC_SIO, true, false, false, true, true);
    gpio_conf(SCSI_IO_DBP,    GPIO_FUNC_SIO, true, false, false, true, true);

#ifdef SCSI_IO_DB8
    gpio_conf(SCSI_IO_DB8,    GPIO_FUNC_SIO, true, false, false, true, true);
    gpio_conf(SCSI_IO_DB9,    GPIO_FUNC_SIO, true, false, false, true, true);
    gpio_conf(SCSI_IO_DB10,   GPIO_FUNC_SIO, true, false, false, true, true);
    gpio_conf(SCSI_IO_DB11,   GPIO_FUNC_SIO, true, false, false, true, true);
    gpio_conf(SCSI_IO_DB12,   GPIO_FUNC_SIO, true, false, false, true, true);
    gpio_conf(SCSI_IO_DB13,   GPIO_FUNC_SIO, true, false, false, true, true);
    gpio_conf(SCSI_IO_DB14,   GPIO_FUNC_SIO, true, false, false, true, true);
    gpio_conf(SCSI_IO_DB15,   GPIO_FUNC_SIO, true, false, false, true, true);
    gpio_conf(SCSI_IO_DBP1,   GPIO_FUNC_SIO, true, false, false, true, true);
#endif

    dbgmsg("Starting Core1 dispatcher");
    mutex_init(&g_core1_mutex);
    multicore_launch_core1(core1_handler);

    initUIDisplay();
#ifdef ZULUCONTROL_FIRMWARE
    webuiI2CDetectClient();
#endif
    if (!g_scsi_initiator)
    {
        // Act as SCSI device / target

        // SCSI control outputs
        //        pin             function       pup   pdown  out    state fast
        gpio_conf(SCSI_OUT_IO,    GPIO_FUNC_SIO, false,false, true,  true, true);
        gpio_conf(SCSI_OUT_MSG,   GPIO_FUNC_SIO, false,false, true,  true, true);

        // REQ pin is switched between PIO and SIO, pull-up makes sure no glitches
        gpio_conf(SCSI_OUT_REQ,   GPIO_FUNC_SIO, true ,false, true,  true, true);

        // Shared pins are changed to input / output depending on communication phase
        gpio_conf(SCSI_IN_SEL,    GPIO_FUNC_SIO, true, false, false, true, true);
        if (SCSI_OUT_CD != SCSI_IN_SEL)
        {
            gpio_conf(SCSI_OUT_CD,    GPIO_FUNC_SIO, false,false, true,  true, true);
        }

        gpio_conf(SCSI_IN_BSY,    GPIO_FUNC_SIO, true, false, false, true, true);
        if (SCSI_OUT_MSG != SCSI_IN_BSY)
        {
            gpio_conf(SCSI_OUT_MSG,    GPIO_FUNC_SIO, false,false, true,  true, true);
        }

        // SCSI control inputs
        //        pin             function       pup   pdown  out    state fast
        gpio_conf(SCSI_IN_ACK,    GPIO_FUNC_SIO, true, false, false, true, false);
        gpio_conf(SCSI_IN_ATN,    GPIO_FUNC_SIO, true, false, false, true, false);
        gpio_conf(SCSI_IN_RST,    GPIO_FUNC_SIO, true, false, false, true, false);

#if defined(ZULUSCSI_WIDE)
    logmsg("Reclock Wide based boards to standardized speed");
    platform_reclock(SPEED_GRADE_BASE_155MHZ);
#elif defined(ZULUSCSI_BLASTER)
    // The RM2 Wi-Fi module no longer needs a lower clock: its PIO SPI divider
    // follows the system clock (CYW43_PIO_CLOCK_DIV_DYNAMIC).
    logmsg("Reclock Blaster based boards to standardized speed");
    platform_reclock(SPEED_GRADE_BASE_203MHZ);
#elif defined(ZULUSCSI_PICO_2)
    logmsg("Reclock Pico 2/2W based boards to standardized speed");
    platform_reclock(SPEED_GRADE_BASE_155MHZ);
#elif defined(ZULUSCSI_MCU_RP20XX)
    logmsg("Reclock RP2040 & Pico 1/1W based boards to standardized speed");
    platform_reclock(SPEED_GRADE_BASE_203MHZ);
#endif

#ifdef ENABLE_AUDIO_OUTPUT_I2S
    if (!g_scsi_initiator)
    {
        logmsg("ZuluSCSI CD Audio enabled - requires DAC");
#  ifdef ZULUSCSI_BLASTER
        bool is_lite = platform_get_board_variant() == BOARD_VARIANT_LITE;
        if (is_lite)
        {
            audio_setup(GPIO_I2S_BCLK_LITE, GPIO_I2S_WS_LITE, GPIO_I2S_DOUT_LITE);
        }
        else
#  endif
        {
            audio_setup(GPIO_I2S_BCLK, GPIO_I2S_WS, GPIO_I2S_DOUT);
        }
    }
#endif

#ifdef ZULUSCSI_RM2
    uint rm2_pins[CYW43_PIN_INDEX_WL_COUNT] = {0};
    rm2_pins[CYW43_PIN_INDEX_WL_REG_ON] = GPIO_RM2_ON;
    rm2_pins[CYW43_PIN_INDEX_WL_DATA_OUT] = GPIO_RM2_DATA;
    rm2_pins[CYW43_PIN_INDEX_WL_DATA_IN] = GPIO_RM2_DATA;
    rm2_pins[CYW43_PIN_INDEX_WL_HOST_WAKE] = GPIO_RM2_DATA;
    rm2_pins[CYW43_PIN_INDEX_WL_CLOCK] = GPIO_RM2_CLK;
    rm2_pins[CYW43_PIN_INDEX_WL_CS] = GPIO_RM2_CS;
    assert(PICO_OK == cyw43_set_pins_wl(rm2_pins));
    
    // The iface check turns on the LED on the RM2 early in the init process
    // Should tell the user that the RM2 is working
    if(platform_network_iface_check())
    {
        logmsg("RM2 found");
    }
    else
    {
        logmsg("RM2 not found");
    }
#endif 

// This should turn on the LED for Pico 1/2 W devices early in the init process
// It should help indicate to the user that interface is working and the board is ready for DaynaPORT
#if  defined(ZULUSCSI_NETWORK) && ! defined(ZULUSCSI_RM2)
    platform_network_iface_check();
#endif

    }
    else
    {
#ifndef PLATFORM_HAS_INITIATOR_MODE
        assert(false);
#else
        // Act as SCSI initiator

        //        pin             function       pup   pdown  out    state fast
        gpio_conf(SCSI_IN_IO,     GPIO_FUNC_SIO, true ,false, false, true, false);
        gpio_conf(SCSI_IN_MSG,    GPIO_FUNC_SIO, true ,false, false, true, false);
        gpio_conf(SCSI_IN_CD,     GPIO_FUNC_SIO, true ,false, false, true, false);
        gpio_conf(SCSI_IN_REQ,    GPIO_FUNC_SIO, true ,false, false, true, false);
        gpio_conf(SCSI_IN_BSY,    GPIO_FUNC_SIO, true, false, false, true, false);
        gpio_conf(SCSI_IN_RST,    GPIO_FUNC_SIO, true, false, false, true, false);
        // Reinitialize OUT_RST to output mode. On RP Pico variant the pin is shared with IN_RST.
        gpio_conf(SCSI_OUT_RST,   GPIO_FUNC_SIO, false, false, true,  true, true);
        gpio_conf(SCSI_OUT_SEL,   GPIO_FUNC_SIO, false,false, true,  true, true);
        gpio_conf(SCSI_OUT_ACK,   GPIO_FUNC_SIO, false,false, true,  true, true);
        gpio_conf(SCSI_OUT_ATN,   GPIO_FUNC_SIO, false,false, true,  true, true);
#endif  // PLATFORM_HAS_INITIATOR_MODE
    }

// Restore COW state after reboot
    volatile uint32_t* scratch0 = (uint32_t *)(WATCHDOG_BASE + WATCHDOG_SCRATCH0_OFFSET);
    volatile uint32_t* scratch1 = (uint32_t *)(WATCHDOG_BASE + WATCHDOG_SCRATCH1_OFFSET);
    if (*scratch0 & REBOOT_ENABLE_COW_BIT)
    {
        g_cow_button_state = REBOOT_COW_BUTTON_STATE_MASK & *scratch1;
    }

#ifndef PIO_FRAMEWORK_ARDUINO_NO_USB
    Serial.begin();
#endif
    scsi_accel_rp2040_init();

#ifdef PLATFORM_AUTH_CHECK_ENABLE
    multicore_fifo_push_blocking((uintptr_t) &platform_auth_check);
#endif
}

void platform_post_sd_card_init() 
{
#if defined(ENABLE_AUDIO_OUTPUT)
    if (!g_scsi_initiator)
    {
# ifdef ENABLE_AUDIO_OUTPUT_I2S
        audio_reclock();
# elif defined(ENABLE_AUDIO_OUTPUT_SPDIF)
        // one-time control setup for DMA channels and second core
        audio_setup();
# endif
    }
#endif // ENABLE_AUDIO_OUTPUT

}

bool platform_is_initiator_mode_enabled()
{
    return g_scsi_initiator;
}

void platform_write_led(bool state)
{
    if (g_led_blinking) return;

    g_led_state = state;

    if (g_scsi_settings.getSystem()->invertStatusLed)
        state = !state;
    pwm_set_chan_level(g_led_pwm.slice, g_led_pwm.chan, state ? PLATFORM_LED_PWM_WRAP : g_led_pwm.level_off);
}

void platform_set_blink_status(bool status)
{
    g_led_blinking = status;
}

void platform_write_led_override(bool state)
{
    g_led_state = state;
    if (g_scsi_settings.getSystem()->invertStatusLed)
        state = !state;
    pwm_set_chan_level(g_led_pwm.slice, g_led_pwm.chan, state ? PLATFORM_LED_PWM_WRAP : g_led_pwm.level_off);

}

void platform_led_breath(bool breath, uint32_t period_ms)
{
    g_led_pwm.period = period_ms == 0 ? PLATFORM_LED_PWM_BREATH_PERIOD_MS : period_ms;
    g_led_pwm.breathing = breath;
}

void platform_disable_led(void)
{
#ifdef ZULUSCSI_BLASTER
    bool skip_test = platform_get_board_variant() == BOARD_VARIANT_LITE;
    int led_pin = platform_get_led_pin(skip_test);
#else
    int led_pin = platform_get_led_pin();
#endif
    //        pin      function       pup   pdown  out    state fast
    gpio_conf(led_pin, GPIO_FUNC_SIO, false,false, false, false, false);
    logmsg("Disabling status LED");
}

uint8_t platform_no_sd_card_on_init_error_code()
{
    return SDIO_ERR_RESPONSE_TIMEOUT;
}

/*****************************************/
/* Crash handlers                        */
/*****************************************/

extern SdFs SD;
extern uint32_t __StackTop;

bool platform_emergency_log_save()
{
    if (g_rawdrive_active)
        return false;
    platform_set_sd_callback(NULL, NULL);
    SD.begin(SD_CONFIG_CRASH);
    FsFile crashfile = SD.open(CRASHFILE, O_WRONLY | O_CREAT | O_TRUNC);

    if (!crashfile.isOpen())
    {
        // Try to reinitialize
        int max_retry = 10;
        while (max_retry-- > 0 && !SD.begin(SD_CONFIG_CRASH));

        crashfile = SD.open(CRASHFILE, O_WRONLY | O_CREAT | O_TRUNC);
    }

    if (crashfile.isOpen())
    {
        uint32_t startpos = 0;
        crashfile.write(log_get_buffer(&startpos));
        crashfile.write(log_get_buffer(&startpos));
        crashfile.flush();
        crashfile.close();
        return true;
    }
    return false;
}


static int32_t usb_log_poll();
static void usb_input_poll();
static usb_input_type_t serial_menu(menu_context_t context);

#ifdef ZULUSCSI_MCU_RP23XX
static const char *cfsr_desc(uint32_t cfsr)
{
    if (cfsr & 0x000000FF) return "MemManage";
    if (cfsr & 0x0000FF00) return "BusFault";
    if (cfsr & 0x00010000) return "UndefInstr";
    if (cfsr & 0x00100000) return "StackOverflow";
    if (cfsr & 0x01000000) return "Unaligned";
    if (cfsr & 0x02000000) return "DivByZero";
    if (cfsr) return "Fault";
    return "No fault";
}
#endif

__attribute__((noinline))
#ifdef ZULUSCSI_MCU_RP20XX
void show_hardfault(uint32_t *sp)
#elif defined(ZULUSCSI_MCU_RP23XX)
void show_hardfault(uint32_t *sp, uint32_t r4, uint32_t r5, uint32_t r6,
    uint32_t r7, uint32_t r8, uint32_t r9, uint32_t r10, uint32_t r11)
#endif
{
    uint32_t pc = sp[6];
    uint32_t lr = sp[5];

    logmsg("--------------");
    logmsg("CRASH!");
    logmsg("Platform: ", g_platform_name);
    logmsg("FW Version: ", g_log_firmwareversion);
    logmsg("scsiDev.cdb: ", bytearray(scsiDev.cdb, 12));
    logmsg("scsiDev.phase: ", (int)scsiDev.phase);
#ifdef ZULUSCSI_MCU_RP23XX
    logmsg("CFSR: ", (uint32_t)scb_hw->cfsr, " ", cfsr_desc(scb_hw->cfsr));
    logmsg("BFAR: ", (uint32_t)scb_hw->bfar, (scb_hw->cfsr & (1 << 15)) ? " valid" : " not valid");
    logmsg("MMFAR: ", (uint32_t)scb_hw->mmfar, (scb_hw->cfsr & (1 << 7)) ? " valid" : " not valid");
#endif
    logmsg("SP: ", (uint32_t)sp);
    logmsg("PC: ", pc);
    logmsg("LR: ", lr);
    logmsg("R0: ", sp[0]);
    logmsg("R1: ", sp[1]);
    logmsg("R2: ", sp[2]);
    logmsg("R3: ", sp[3]);
#ifdef ZULUSCSI_MCU_RP23XX
    logmsg("R4: ", r4);
    logmsg("R5: ", r5);
    logmsg("R6: ", r6);
    logmsg("R7: ", r7);
    logmsg("R8: ", r8);
    logmsg("R9: ", r9);
    logmsg("R10: ", r10);
    logmsg("R11: ", r11);
    logmsg("R12: ", sp[4]);
#endif
    uint32_t *p = (uint32_t*)((uint32_t)sp & ~3);

    for (int i = 0; i < 8; i++)
    {
        if (p == &__StackTop) break; // End of stack

        logmsg("STACK ", (uint32_t)p, ":    ", p[0], " ", p[1], " ", p[2], " ", p[3]);
        p += 4;
    }

    bool log_saved = platform_emergency_log_save();

    while (1)
    {
        if (!log_saved)
        {
            log_saved = platform_emergency_log_save();
        }

        usb_log_poll();
        // Flash the crash address on the LED
        // Short pulse means 0, long pulse means 1
        int base_delay = 500;
        for (int i = 31; i >= 0; i--)
        {
            LED_OFF();
            for (int j = 0; j < base_delay; j++) busy_wait_ms(1);

            int delay = (pc & (1 << i)) ? (3 * base_delay) : base_delay;
            LED_ON();
            for (int j = 0; j < delay; j++) busy_wait_ms(1);
            LED_OFF();
        }

        for (int j = 0; j < base_delay * 10; j++) busy_wait_ms(1);
    }
}

__attribute__((naked, interrupt))
void isr_hardfault(void)
{
#ifdef ZULUSCSI_MCU_RP20XX
    // Copies stack pointer into first argument
    asm("mrs r0, msp\n"
        "bl show_hardfault": : : "r0");
#elif defined(ZULUSCSI_MCU_RP23XX)
    // Copies stack pointer and R4..R7 into function arguments
    // Copies stack pointer and R4..R11 into function arguments
    // Reuses stack from beginning in case we have overflowed it (we don't need to return)
    extern uint32_t __StackTop; // From rp2350.ld
    register uint32_t stacktop asm("r1") = (uint32_t)&__StackTop;
    asm("mrs r0, msp\n"
        "msr msp, %0\n"
        "mov r1, r4\n"
        "mov r2, r5\n"
        "mov r3, r6\n"
        "stmdb sp!, {r7, r8, r9, r10, r11}\n"
        "bl show_hardfault": : "r"(stacktop) : "r0");
#endif
}


/*****************************************/
/* Debug logging and watchdog            */
/*****************************************/

static bool usb_serial_connected()
{
#ifdef PIO_FRAMEWORK_ARDUINO_NO_USB
    return false;
#endif

    static bool connected;
    static uint32_t last_check_time;

#ifdef PLATFORM_MASS_STORAGE
    if (platform_msc_lock_get()) return connected; // Avoid re-entrant USB events
#endif

    if (last_check_time == 0 || (uint32_t)(millis() - last_check_time) > 50)
    {
        connected = bool(Serial);
        last_check_time = millis();
    }

    return connected;
}

bool platform_serial_connected()
{
    return usb_serial_connected();
}

uint32_t platform_write_to_serial(uint8_t* data, uint32_t len)
{
    if (len > 0 && usb_serial_connected() && Serial.availableForWrite())
    {
        if (len > CFG_TUD_CDC_EP_BUFSIZE) len = CFG_TUD_CDC_EP_BUFSIZE;
        return Serial.write(data, len);
    }
    return 0;
}


// How often platform_reset_watchdog() below is allowed to push the log to USB.
// It is called from the SCSI command path, so this is what keeps the USB stack
// off that hot path while still letting long-running loops report progress.
#define USB_LOG_POLL_INTERVAL_MS 50

// A line written by platform_write_console() has not been ended
static bool g_usb_console_line_open;

// Position in the log buffer up to which the log has been sent to USB
static uint32_t g_usb_log_pos;

// Send log data to USB UART if USB is connected.
// Data is retrieved from the shared log ring buffer and
// this function sends as much as fits in USB CDC buffer.
//
// This is normally called by platform_reset_watchdog() in
// the normal polling loop. If code hangs, the watchdog_callback()
// also starts calling this after 2 seconds.
// This ensures that log messages get passed even if code hangs,
// but does not unnecessarily delay normal execution.
static int32_t usb_log_poll()
{
#ifndef PIO_FRAMEWORK_ARDUINO_NO_USB
    uint32_t &logpos = g_usb_log_pos;

    if (!usb_serial_connected()) return -1;

#ifdef PLATFORM_MASS_STORAGE
    if (platform_msc_lock_get()) return -1; // Avoid re-entrant USB events
#endif

    if (g_log_lock)
        return -1;

    // Retrieve pointer to log start and determine number of bytes available.
    uint32_t available = 0;
    const char *data = log_get_buffer(&logpos, &available);
    if (available == 0) return 0;

    // Limit to CDC packet size
    uint32_t len = available;
    if (len > CFG_TUD_CDC_EP_BUFSIZE) len = CFG_TUD_CDC_EP_BUFSIZE;

    // If the USB CDC buffer is full this may write nothing at all
    uint32_t actual = 0;
    if (g_usb_console_line_open)
    {
        // Start the log output on a new line
        if (Serial.availableForWrite() < 2) return available;
        Serial.write((const uint8_t *)"\r\n", 2);
        g_usb_console_line_open = false;
    }
    if (Serial.availableForWrite())
    {
        actual = Serial.write(data, len);
    }

    // Rewind the read position by the number of bytes that were not sent,
    // so that they are retried on the next poll instead of being dropped.
    logpos -= available - actual;
    return available - actual;
#else
    return -1;
#endif // PIO_FRAMEWORK_ARDUINO_NO_USB
}

void platform_flush_usb_log()
{
    uint32_t flush_start = millis();
    while (usb_log_poll() > 0 && (uint32_t)(millis() - flush_start) < 250)
    {
        platform_reset_watchdog();
    }
}

void platform_write_console(const char *text)
{
    if (!platform_serial_connected()) return;
    platform_flush_usb_log();

    const uint8_t *p = (const uint8_t *)text;
    uint32_t remaining = strlen(text);
    uint32_t start = millis();
    while (remaining > 0 && (uint32_t)(millis() - start) < 100)
    {
        uint32_t sent = platform_write_to_serial((uint8_t *)p, remaining);
        if (sent > 0) start = millis();
        p += sent;
        remaining -= sent;
        platform_reset_watchdog();
    }

    size_t len = strlen(text);
    g_usb_console_line_open = (len > 0 && text[len - 1] != '\n');
}

uint32_t platform_write_console_nonblocking(const char *text, uint32_t len)
{
#ifndef PIO_FRAMEWORK_ARDUINO_NO_USB
    if (len == 0 || g_log_lock || !usb_serial_connected()) return 0;

#ifdef PLATFORM_MASS_STORAGE
    if (platform_msc_lock_get()) return 0; // Avoid re-entrant USB events
#endif

    // Do not split log lines that are still being sent
    if (log_get_buffer_len() != g_usb_log_pos) return 0;

    uint32_t sent = platform_write_to_serial((uint8_t *)text, len);
    if (sent > 0)
    {
        g_usb_console_line_open = (text[sent - 1] != '\n');
    }
    return sent;
#else
    return 0;
#endif
}

// Grab input from USB Serial terminal
static void usb_input_poll()
{
    serial_menu(MENU_CONTEXT_TARGET_MAIN);
}

// Use ADC to implement supply voltage monitoring for the +3.0V rail.
// This works by sampling the temperature sensor channel, which has
// a voltage of 0.7 V, allowing to calculate the VDD voltage.
static void adc_poll()
{
#if PLATFORM_VDD_WARNING_LIMIT_mV > 0
    static bool initialized = false;
    static int lowest_vdd_seen = PLATFORM_VDD_WARNING_LIMIT_mV;
    static uint32_t pending_warning_time = 0;

    if (!initialized)
    {
        adc_init();
        adc_set_temp_sensor_enabled(true);
        adc_set_clkdiv(65535); // Lowest samplerate, about 2 kHz
#if defined(ZULUSCSI_BLASTER) || defined(ZULUSCSI_WIDE)
        adc_select_input(8);
#else
        adc_select_input(4);
#endif
        adc_fifo_setup(true, false, 0, false, false);
        adc_run(true);
        initialized = true;
    }

#ifdef ENABLE_AUDIO_OUTPUT_SPDIF
    /*
    * If ADC sample reads are done, either via direct reading, FIFO, or DMA,
    * at the same time a SPI DMA write begins, it appears that the first
    * 16-bit word of the DMA data is lost. This causes the bitstream to glitch
    * and audio to 'pop' noticably. For now, just disable ADC reads when audio
    * is playing.
    */
   if (audio_is_active()) return;
#endif  // ENABLE_AUDIO_OUTPUT_SPDIF

    int adc_value_max = 0;
    while (!adc_fifo_is_empty())
    {
        int adc_value = adc_fifo_get();
        if (adc_value > adc_value_max) adc_value_max = adc_value;
    }

    // adc_value = 700mV * 4096 / Vdd
    // => Vdd = 700mV * 4096 / adc_value
    // To avoid wasting time on division, compare against
    // limit directly.
    const int limit = (700 * 4096) / PLATFORM_VDD_WARNING_LIMIT_mV;
    if (adc_value_max > limit)
    {
        // Keep track of the lowest Vdd, but log only after a delay.
        // This avoids spurious warnings on power-off.
        int vdd_mV = (700 * 4096) / adc_value_max;
        if (vdd_mV < lowest_vdd_seen - 50)
        {
            pending_warning_time = millis();
            lowest_vdd_seen = vdd_mV;
        }
    }

    if (pending_warning_time > 0 && (uint32_t)(millis() - pending_warning_time) > PLATFORM_VDD_WARNING_DELAY_ms)
    {
        logmsg("WARNING: Detected supply voltage drop to ", lowest_vdd_seen, "mV. Verify power supply is adequate.");
        pending_warning_time = 0;
    }
#endif // PLATFORM_VDD_WARNING_LIMIT_mV > 0
}

static void led_pwm_breath_poll()
{
    if (!g_led_pwm.breathing) return;

    // The pwm level when it reaches half way of the total breath period
    const uint32_t breath_level_mark = PLATFORM_LED_PWM_WRAP / PLATFORM_LED_PWM_BREATH_DIV;
    const int32_t increment_diff = (int32_t)g_led_pwm.level_off - breath_level_mark;

    // The period between pwm level changes
    const uint32_t increment_period =  g_led_pwm.period / 2 / abs(increment_diff);

    static uint32_t tick = 0;
    static uint32_t start_time = millis();
    if ((uint32_t)(millis() - start_time) > increment_period)
    {
        start_time = millis();

        if (tick == 0)
        {
            g_led_pwm.breath_level = g_led_pwm.level_off;
        }
        else if (tick < g_led_pwm.period / 2)
        {
            g_led_pwm.breath_level = g_led_pwm.level_off - ((int32_t)tick * increment_diff / (g_led_pwm.period / 2));

        }
        else if(tick == g_led_pwm.period / 2)
        {
            g_led_pwm.breath_level = breath_level_mark;
        }
        else
        {
            g_led_pwm.breath_level = breath_level_mark + ((int32_t)(tick - g_led_pwm.period / 2) * increment_diff / (g_led_pwm.period / 2));

        }
        // only set the led level if the LED is in the off state
        if (g_led_state == false)
        {
            // trim g_led_pwm.breath_level
            if (breath_level_mark > g_led_pwm.level_off)
            {
                if (g_led_pwm.breath_level < g_led_pwm.level_off)
                    g_led_pwm.breath_level = g_led_pwm.level_off;
                else if (g_led_pwm.breath_level > breath_level_mark )
                    g_led_pwm.breath_level = breath_level_mark;
            }
            else
            {
                if (g_led_pwm.breath_level < breath_level_mark)
                    g_led_pwm.breath_level = breath_level_mark;
                else if (g_led_pwm.breath_level > g_led_pwm.level_off)
                    g_led_pwm.breath_level = g_led_pwm.level_off;
            }
            pwm_set_chan_level(g_led_pwm.slice, g_led_pwm.chan, g_led_pwm.breath_level);

        }
        
        if (tick < g_led_pwm.period)
            tick++;
        else
            tick = 0;
    }
}

#ifdef G_LOGGER

bool firstLog = true;

extern "C" void WriteGLog(const char *str)
{
    FsFile fileHandle;
    FsVolume *vol = SD.vol();
    char p[64];
    strcpy(p, "glog_run.txt");

    if (SD.exists(p) && firstLog)
    {
        firstLog = false;
        SD.remove(p);
    }
    if (SD.exists(p))
    {
        fileHandle= vol->open(p, O_RDWR | O_APPEND | O_AT_END);
    }
    else
    {
        fileHandle= vol->open(p, O_WRONLY | O_CREAT);
    }

    fileHandle.write(str, strlen(str));
    fileHandle.flush();
    fileHandle.close();

    strcpy(p, "glog_all.txt");

    if (SD.exists(p))
    {
        fileHandle= vol->open(p, O_RDWR | O_APPEND | O_AT_END);
    }
    else
    {
        fileHandle= vol->open(p, O_WRONLY | O_CREAT);
    }

    fileHandle.write(str, strlen(str));
    fileHandle.flush();
    fileHandle.close();
}
#endif

// This function is called for every log message.
void platform_log(const char *s)
{
#ifdef G_LOGGER
    WriteGLog(s);
#endif

    if (g_uart_initialized)
    {
        uart_puts(uart0, s);
    }
}

static int g_watchdog_timeout;
static bool g_watchdog_initialized;

static void watchdog_callback(unsigned alarm_num)
{
    g_watchdog_timeout -= 1000;

    if (g_watchdog_timeout < WATCHDOG_CRASH_TIMEOUT - 1000)
    {
        // Been stuck for at least a second, start dumping USB log
        usb_log_poll();
    }

    if (g_watchdog_timeout <= WATCHDOG_CRASH_TIMEOUT - WATCHDOG_BUS_RESET_TIMEOUT)
    {
        if (!scsiDev.resetFlag || !g_scsiHostPhyReset)
        {
            logmsg("--------------");
            logmsg("WATCHDOG TIMEOUT, attempting bus reset");
            logmsg("Platform: ", g_platform_name);
            logmsg("FW Version: ", g_log_firmwareversion);
            logmsg("GPIO states: out ", sio_hw->gpio_out, " oe ", sio_hw->gpio_oe, " in ", sio_hw->gpio_in);
            logmsg("scsiDev.cdb: ", bytearray(scsiDev.cdb, 12));
            logmsg("scsiDev.phase: ", (int)scsiDev.phase);
            scsi_accel_log_state();


            uint32_t msp;
            asm volatile ("MRS %0, msp" : "=r" (msp) );

            uint32_t *p =  (uint32_t*)msp;

            for (int i = 0; i < 8; i++)
            {
            if (p == &__StackTop) break; // End of stack

                logmsg("STACK ", (uint32_t)p, ":    ", p[0], " ", p[1], " ", p[2], " ", p[3]);
                p += 4;
            }

            scsiDev.resetFlag = 1;
            g_scsiHostPhyReset = true;
        }

        if (g_watchdog_timeout <= 0)
        {
            logmsg("--------------");
            logmsg("WATCHDOG TIMEOUT, already attempted bus reset, rebooting");
            logmsg("Platform: ", g_platform_name);
            logmsg("FW Version: ", g_log_firmwareversion);
            logmsg("GPIO states: out ", sio_hw->gpio_out, " oe ", sio_hw->gpio_oe, " in ", sio_hw->gpio_in);
            logmsg("scsiDev.cdb: ", bytearray(scsiDev.cdb, 12));
            logmsg("scsiDev.phase: ", (int)scsiDev.phase);

            uint32_t msp;
            asm volatile ("MRS %0, msp" : "=r" (msp) );
            uint32_t *p =  (uint32_t*)msp;

            for (int i = 0; i < 8; i++)
            {
                if (p == &__StackTop) break; // End of stack

                logmsg("STACK ", (uint32_t)p, ":    ", p[0], " ", p[1], " ", p[2], " ", p[3]);
                p += 4;
            }

            usb_log_poll();

            platform_emergency_log_save();

            platform_boot_to_main_firmware();
        }
    }

    hardware_alarm_set_target(alarm_num, delayed_by_ms(get_absolute_time(), 1000));
}

#ifdef SD_USE_RP2350_SDIO
// SD card CRC errors are collected for this long before they are reported to the log
#define SD_CRC_ERROR_WINDOW_MS 5000

// Report SD card CRC errors to the log.
// The individual errors go only to the debug log, because the transfers are retried.
// The first error starts a window, and the total counts are reported when it ends.
static void sd_crc_error_poll()
{
    static rp2350_sdio_crc_errors_t reported = {}; // Counts that were included in previous reports
    static bool window_active = false;
    static uint32_t window_start = 0;

    rp2350_sdio_crc_errors_t errors;
    rp2350_sdio_get_crc_errors(&errors);

    int read = errors.read_errors - reported.read_errors;
    int write = errors.write_errors - reported.write_errors;
    int response = errors.response_errors - reported.response_errors;
    int total = read + write + response;

    if (!window_active)
    {
        if (total > 0)
        {
            window_active = true;
            window_start = millis();
        }
        return;
    }

    uint32_t elapsed = (uint32_t)(millis() - window_start);
    if (elapsed >= SD_CRC_ERROR_WINDOW_MS)
    {
        logmsg("WARNING: ", total, " SD card CRC errors in the last ", (int)((elapsed + 500) / 1000),
               " seconds (read: ", read, ", write: ", write, ", command response: ", response, ")");
        reported = errors;
        window_active = false;
    }
}
#endif

// This function can be used to periodically reset watchdog timer for crash handling.
// It can also be left empty if the platform does not use a watchdog timer.
void platform_reset_watchdog()
{
    g_watchdog_timeout = WATCHDOG_CRASH_TIMEOUT;

    if (!g_watchdog_initialized)
    {
        int alarm_num = -1;
        for (int i = 0; i < NUM_GENERIC_TIMERS; i++)
        {
            if (!hardware_alarm_is_claimed(i))
            {
                alarm_num = i;
                break;
            }
        }
        if (alarm_num == -1)
        {
            logmsg("No free watchdog hardware alarms to claim");
            return;
        }
        hardware_alarm_claim(alarm_num);
        hardware_alarm_set_callback(alarm_num, &watchdog_callback);
        hardware_alarm_set_target(alarm_num, delayed_by_ms(get_absolute_time(), 1000));
        g_watchdog_initialized = true;
    }

    // USB log is polled here as well, not only from platform_poll(). Every
    // loop that can run for a while kicks the watchdog -- the SCSI command
    // path, image creation, the SD-card-absent wait in zuluscsi_setup(), the
    // SCA dynamic-ID poll -- and several of those never reach platform_poll(),
    // so without this they produce no USB serial output at all while they run.
    // The SD-card-absent wait is the one users meet first: with no card there
    // is nowhere to write zululog.txt either, so USB is the only way to see
    // why the board is unhappy.
    //
    // Rate-limited because the SCSI command path calls this often enough that
    // polling every time walks into the TinyUSB stack thousands of times a
    // second. That is where a "ep 80 was already available" panic came from,
    // and it is far more often than a CDC endpoint can drain regardless.
    static uint32_t last_usb_log_poll = 0;
    uint32_t now = millis();
    if ((uint32_t)(now - last_usb_log_poll) >= USB_LOG_POLL_INTERVAL_MS)
    {
        last_usb_log_poll = now;
#ifdef SD_USE_RP2350_SDIO
        // Done here for the same reason as the USB log, so that errors get reported
        // also in the SD-card-absent wait.
        sd_crc_error_poll();
#endif
        usb_log_poll();
    }
}

// Poll function that is called every few milliseconds.
// Can be left empty or used for platform-specific processing.
void platform_poll()
{
    usb_input_poll();
    usb_log_poll();
    serialDeviceMenuPoll();
    adc_poll();
    led_pwm_breath_poll();

#ifdef SD_USE_RP2350_SDIO
    // Retry a buffered SD card write if it failed in the background
    rp2350_sdio_sdfat_poll();
#endif

#if defined(ENABLE_AUDIO_OUTPUT_SPDIF) || defined(ENABLE_AUDIO_OUTPUT_I2S)
    if (!g_scsi_initiator)
    {
        audio_poll();
    }
#endif // ENABLE_AUDIO_OUTPUT_SPDIF

#ifdef PLATFORM_HAS_SNIFFER
    // This does nothing if the sniffer is not enabled
    platform_sniffer_poll();
#endif

#ifdef ZULUCONTROL_FIRMWARE
    if (scsiDev.phase == BUS_FREE)
        zuluWebUITask();
#endif
}

void platform_reset_mcu(uint32_t reset_in_ms)
{
    if (g_uf2_mode)
        reset_usb_boot(0, 0);
    else
        watchdog_reboot(0, 0, reset_in_ms);
}

const uint8_t* platform_get_8byte_mcu_id()
{
    static uint8_t mcu_id[8] = {0};
    static bool filled = false;
    if (!filled)
    {
        pico_unique_board_id_t board_id;
        pico_get_unique_board_id(&board_id);
        memcpy(mcu_id, board_id.id, sizeof(mcu_id));
        filled = true;
    }
    return mcu_id;
}

#if defined(ENABLE_AUDIO_OUTPUT_SPDIF) || defined(GPIO_I2C_SDA)
static void
platform_init_buttons()
{
    static bool init_buttons = false;

    if (!init_buttons) {
        // SDA = button 1, SCL = button 2
        init_buttons = true;
        //        pin             function       pup   pdown  out    state  fast
        gpio_conf(GPIO_I2C_SDA,   GPIO_FUNC_SIO, true, false, false, false, false);
        gpio_conf(GPIO_I2C_SCL,   GPIO_FUNC_SIO, true, false, false, false, false);
    }
}
#endif

uint8_t platform_get_buttons()
{
    uint8_t buttons = 0;

#if defined(ENABLE_AUDIO_OUTPUT_SPDIF)
    if (g_scsi_settings.getSystem()->enableCDAudio)
    {   // pulled to VCC via resistor, sinking when pressed
        if (!gpio_get(GPIO_EXP_SPARE)) buttons |= 1;
    }
    else if (!g_i2c_claimed)
    {
        platform_init_buttons();
        // SDA = button 1, SCL = button 2
        if (!gpio_get(GPIO_I2C_SDA)) buttons |= 1;
        if (!gpio_get(GPIO_I2C_SCL)) buttons |= 2;
    }
#elif defined(ZULUSCSI_WIDE) && defined(GPIO_EJECT_BTN)
    // EJECT_BTN = 1
    if (!gpio_get(GPIO_EJECT_BTN)) buttons |= 1;
#elif defined(GPIO_I2C_SDA)
    if (!g_i2c_claimed)
    {
        platform_init_buttons();
        // SDA = button 1, SCL = button 2
        if (!gpio_get(GPIO_I2C_SDA)) buttons |= 1;
        if (!gpio_get(GPIO_I2C_SCL)) buttons |= 2;
    }
#  ifdef GPIO_EJECT_BTN
    // EJECT_BTN = 4
    if (!gpio_get(GPIO_EJECT_BTN)) buttons |= 4;
#  endif
#endif // defined(ENABLE_AUDIO_OUTPUT_SPDIF)
    // Virtual buttons from console
    if (g_console_buttons != 0)
    {
        buttons |= g_console_buttons;
        g_console_buttons = 0;
    }

    // Simple debouncing logic: handle button releases after 100 ms delay.
    static uint32_t debounce;
    static uint8_t buttons_debounced = 0;

    if (buttons != 0)
    {
        buttons_debounced = buttons;
        debounce = millis();
    }
    else if ((uint32_t)(millis() - debounce) > 100)
    {
        buttons_debounced = 0;
    }

    return buttons_debounced;
}

uint8_t platform_phy_eject_button()
{
#ifdef GPIO_EJECT_BTN
#  ifdef ZULUSCSI_BLASTER
    return 3;
#  else
    return 1;
#  endif
#else
    return 0;
#endif
}

void platform_set_eject_button(uint8_t eject_button)
{
    if (eject_button == 0) return;
    uint8_t eject_btn_bit = 1 << (eject_button - 1);
    g_enabled_eject_buttons |= eject_btn_bit;
}

void platform_set_cow_button(uint8_t cow_button)
{
    g_enabled_cow_buttons |= cow_button & ((EJECT_BTN_MASK << 1) | 1);
}

uint8_t platform_get_cow_buttons_override()
{
    return g_cow_button_state;
}


#if defined(ZULUSCSI_WIDE) && defined(DYNAMIC_SCSI_ID)
bool platform_is_sca()
{
    return g_is_sca;
}
#endif

/************************************/
/* ROM drive in extra flash space   */
/************************************/

#ifdef PLATFORM_HAS_ROM_DRIVE

uint32_t platform_get_romdrive_maxsize()
{
    if (g_flash_chip_size >= ROMDRIVE_OFFSET)
    {
        return g_flash_chip_size - ROMDRIVE_OFFSET;
    }
    else
    {
        // Failed to read flash chip size, default to 2 MB
        return 2048 * 1024 - ROMDRIVE_OFFSET;
    }
}

bool platform_read_romdrive(uint8_t *dest, uint32_t start, uint32_t count)
{
    xip_ctrl_hw->stream_ctr = 0;

    while (!(xip_ctrl_hw->stat & XIP_STAT_FIFO_EMPTY))
    {
        (void) xip_ctrl_hw->stream_fifo;
    }

    xip_ctrl_hw->stream_addr = start + ROMDRIVE_OFFSET;
    xip_ctrl_hw->stream_ctr = count / 4;

    // Transfer happens in multiples of 4 bytes
    assert(start < platform_get_romdrive_maxsize());
    assert((count & 3) == 0);
    assert((((uint32_t)dest) & 3) == 0);

    uint32_t *dest32 = (uint32_t*)dest;
    uint32_t words_remain = count / 4;
    while (words_remain > 0)
    {
        if (!(xip_ctrl_hw->stat & XIP_STAT_FIFO_EMPTY))
        {
            *dest32++ = xip_ctrl_hw->stream_fifo;
            words_remain--;
        }
    }

    return true;
}

bool platform_write_romdrive(const uint8_t *data, uint32_t start, uint32_t count)
{
    assert(start < platform_get_romdrive_maxsize());
    assert((count % PLATFORM_ROMDRIVE_PAGE_SIZE) == 0);

    // XIP is disabled during flashing so interrupts and
    // core1 handlers must be blocked.
    mutex_enter_blocking(&g_core1_mutex);
    uint32_t saved_irq = save_and_disable_interrupts();

    flash_range_erase(start + ROMDRIVE_OFFSET, count);
    flash_range_program(start + ROMDRIVE_OFFSET, data, count);

#ifdef ZULUSCSI_MCU_RP23XX
    set_flash_clock();
#endif

    restore_interrupts(saved_irq);
    mutex_exit(&g_core1_mutex);
    return true;
}

#endif // PLATFORM_HAS_ROM_DRIVE

/*******************************************/
/* Direct flash region access              */
/*******************************************/

// ROMDRIVE_OFFSET comes from the flash map in ZuluSCSI_platform.h. It is the
// first byte past the profile store, and the map is only self-consistent if
// the firmware really is limited to the space ahead of the settings area --
// which is the linker's job, driven by program_flash_allocation. Check that
// the two descriptions of the same boundary still agree.
#ifdef PLATFORM_FLASH_PROGRAM_ALLOCATION
static_assert(PLATFORM_FLASH_PROGRAM_ALLOCATION == PLATFORM_FLASH_FIRMWARE_SIZE,
              "program_flash_allocation in platformio.ini and "
              "PLATFORM_FLASH_FIRMWARE_SIZE in ZuluSCSI_platform.h disagree; the "
              "firmware would run into the settings area or waste flash ahead of it");
#endif
static_assert(ROMDRIVE_OFFSET == 1273856,
              "the ROM drive has moved -- boards already carrying a ROM drive in "
              "flash would no longer find it");
static_assert((PLATFORM_FLASH_SETTINGS_OFFSET % PLATFORM_FLASH_SECTOR_SIZE) == 0 &&
              (PLATFORM_FLASH_SETTINGS_SIZE % PLATFORM_FLASH_SECTOR_SIZE) == 0 &&
              (PLATFORM_FLASH_PROFILES_OFFSET % PLATFORM_FLASH_SECTOR_SIZE) == 0 &&
              (PLATFORM_FLASH_PROFILES_SIZE % PLATFORM_FLASH_SECTOR_SIZE) == 0,
              "every flash region has to start and end on an erase sector");

// Reads bypass the XIP cache and the memory-mapped window entirely by
// streaming the flash controller's FIFO, the same mechanism
// platform_read_romdrive() uses. Nothing is cached on the way, so a read
// issued right after a program never returns a stale line.
//
// Like platform_read_romdrive(), this does not lock g_core1_mutex: the
// stream FIFO is a single shared resource, so callers must not stream from
// both cores at once.
bool platform_flash_read(uint32_t flash_offset, void *dest, uint32_t count)
{
    uint8_t *out = (uint8_t *)dest;

    while (count > 0)
    {
        // The FIFO deals in whole words at word-aligned addresses; anything
        // else is handled by reading around the request and copying out the
        // part that was asked for.
        uint32_t aligned = flash_offset & ~3u;
        uint32_t skip = flash_offset - aligned;
        uint32_t words = (skip + count + 3) / 4;
        uint32_t buffer[64];

        const uint32_t max_words = sizeof(buffer) / sizeof(buffer[0]);
        if (words > max_words) words = max_words;

        xip_ctrl_hw->stream_ctr = 0;
        while (!(xip_ctrl_hw->stat & XIP_STAT_FIFO_EMPTY))
        {
            (void) xip_ctrl_hw->stream_fifo;
        }

        xip_ctrl_hw->stream_addr = aligned;
        xip_ctrl_hw->stream_ctr = words;

        uint32_t got = 0;
        while (got < words)
        {
            if (!(xip_ctrl_hw->stat & XIP_STAT_FIFO_EMPTY))
            {
                buffer[got++] = xip_ctrl_hw->stream_fifo;
            }
        }

        uint32_t available = words * 4 - skip;
        uint32_t n = (count < available) ? count : available;
        memcpy(out, (const uint8_t *)buffer + skip, n);

        out += n;
        flash_offset += n;
        count -= n;
    }

    return true;
}

bool platform_flash_erase(uint32_t flash_offset, uint32_t count)
{
    if ((flash_offset % PLATFORM_FLASH_SECTOR_SIZE) != 0 ||
        (count % PLATFORM_FLASH_SECTOR_SIZE) != 0)
    {
        logmsg("platform_flash_erase(): offset ", (int)flash_offset, " count ", (int)count,
               " is not sector aligned");
        return false;
    }

    // XIP is disabled during flashing so interrupts and
    // core1 handlers must be blocked.
    mutex_enter_blocking(&g_core1_mutex);
    uint32_t saved_irq = save_and_disable_interrupts();

    flash_range_erase(flash_offset, count);

#ifdef ZULUSCSI_MCU_RP23XX
    set_flash_clock();
#endif

    restore_interrupts(saved_irq);
    mutex_exit(&g_core1_mutex);
    return true;
}

bool platform_flash_program(uint32_t flash_offset, const uint8_t *data, uint32_t count)
{
    if ((flash_offset % PLATFORM_FLASH_PROGRAM_SIZE) != 0 ||
        (count % PLATFORM_FLASH_PROGRAM_SIZE) != 0)
    {
        logmsg("platform_flash_program(): offset ", (int)flash_offset, " count ", (int)count,
               " is not program-page aligned");
        return false;
    }

    mutex_enter_blocking(&g_core1_mutex);
    uint32_t saved_irq = save_and_disable_interrupts();

    flash_range_program(flash_offset, data, count);

#ifdef ZULUSCSI_MCU_RP23XX
    set_flash_clock();
#endif

    restore_interrupts(saved_irq);
    mutex_exit(&g_core1_mutex);
    return true;
}

#ifdef PLATFORM_AUTH_CHECK_ENABLE

/*************************************************/
/* Public key check to distinguish 1st party devices */
/*************************************************/

static uint32_t adler32(const uint8_t *buf, size_t len)
{
    uint32_t s1 = 1, s2 = 0;
    for (size_t n = 0; n < len; n++) {
       s1 = (s1 + buf[n]) % 65521;
       s2 = (s2 + s1) % 65521;
    }
    return (s2 << 16) | s1;
}

static void format_hexstring(const uint8_t *buf, size_t len, char *dest, size_t destlen)
{
    assert(destlen >= len * 2 + 1);
    const char *nibble = "0123456789ABCDEF";
    for (size_t i = 0; i < len; i++)
    {
        dest[i * 2] = nibble[buf[i] >> 4];
        dest[i * 2 + 1] = nibble[buf[i] & 0x0F];
    }
    dest[len * 2] = '\0';
}

static void platform_auth_check()
{
    const uint8_t *randid = PLATFORM_AUTH_CHECK_RANDID_ADDR;
    const uint8_t *signature = PLATFORM_AUTH_CHECK_SIGNATURE_ADDR;
    const uint8_t pubkey[] = PLATFORM_AUTH_CHECK_PUBKEY;
    if (compact_ed25519_verify(signature, pubkey, randid, PLATFORM_AUTH_CHECK_RANDID_SIZE))
    {
        // Signature is valid, print it in log to permit offline validation
        char serial[33];
        char sighashstr[9];
        uint32_t sighash = __builtin_bswap32(adler32(signature, ED25519_SIGNATURE_SIZE));
        format_hexstring(randid, PLATFORM_AUTH_CHECK_RANDID_SIZE, serial, sizeof(serial));
        format_hexstring((uint8_t*)&sighash, 4, sighashstr, sizeof(sighashstr));
        logmsg("Running on genuine ", g_platform_name);
        logmsg("Signature: ", serial, " ", sighashstr);
    }
    else
    {
        logmsg("Hardware not produced by Rabbit Hole Computing or its associates");
        logmsg("Hardware support provided on a best-effort basis only");
        logmsg("Please support the open-source ZuluSCSI Firmware project! See https://github.com/ZuluSCSI");
    }
}

#endif

#ifndef RP2MCU_USE_CPU_PARITY

/**********************************************/
/* Mapping from data bytes to GPIO BOP values */
/**********************************************/

/* A lookup table is the fastest way to calculate parity and convert the IO pin mapping for data bus.
 * For RP2040 we expect that the bits are consecutive and in order.
 * The PIO-based parity scheme also requires that the lookup table is aligned to 512-byte increment.
 * The parity table is placed into SRAM4 area to reduce bus contention.
 */

#define PARITY(n) ((1 ^ (n) ^ ((n)>>1) ^ ((n)>>2) ^ ((n)>>3) ^ ((n)>>4) ^ ((n)>>5) ^ ((n)>>6) ^ ((n)>>7)) & 1)
#ifdef ZULUSCSI_BLASTER
# define X(n) (\
    ((n & 0x01) ? 0 : (1 << 0)) | \
    ((n & 0x02) ? 0 : (1 << 1)) | \
    ((n & 0x04) ? 0 : (1 << 2)) | \
    ((n & 0x08) ? 0 : (1 << 3)) | \
    ((n & 0x10) ? 0 : (1 << 4)) | \
    ((n & 0x20) ? 0 : (1 << 5)) | \
    ((n & 0x40) ? 0 : (1 << 6)) | \
    ((n & 0x80) ? 0 : (1 << 7)) | \
    (PARITY(n)  ? 0 : (1 << 8)) \
)
#else
# define X(n) (\
    ((n & 0x01) ? 0 : (1 << SCSI_IO_DB0)) | \
    ((n & 0x02) ? 0 : (1 << SCSI_IO_DB1)) | \
    ((n & 0x04) ? 0 : (1 << SCSI_IO_DB2)) | \
    ((n & 0x08) ? 0 : (1 << SCSI_IO_DB3)) | \
    ((n & 0x10) ? 0 : (1 << SCSI_IO_DB4)) | \
    ((n & 0x20) ? 0 : (1 << SCSI_IO_DB5)) | \
    ((n & 0x40) ? 0 : (1 << SCSI_IO_DB6)) | \
    ((n & 0x80) ? 0 : (1 << SCSI_IO_DB7)) | \
    (PARITY(n)  ? 0 : (1 << SCSI_IO_DBP)) \
)
#endif

const uint16_t g_scsi_parity_lookup[256] __attribute__((aligned(512), section(".scratch_x.parity"))) =
{
    X(0x00), X(0x01), X(0x02), X(0x03), X(0x04), X(0x05), X(0x06), X(0x07), X(0x08), X(0x09), X(0x0a), X(0x0b), X(0x0c), X(0x0d), X(0x0e), X(0x0f),
    X(0x10), X(0x11), X(0x12), X(0x13), X(0x14), X(0x15), X(0x16), X(0x17), X(0x18), X(0x19), X(0x1a), X(0x1b), X(0x1c), X(0x1d), X(0x1e), X(0x1f),
    X(0x20), X(0x21), X(0x22), X(0x23), X(0x24), X(0x25), X(0x26), X(0x27), X(0x28), X(0x29), X(0x2a), X(0x2b), X(0x2c), X(0x2d), X(0x2e), X(0x2f),
    X(0x30), X(0x31), X(0x32), X(0x33), X(0x34), X(0x35), X(0x36), X(0x37), X(0x38), X(0x39), X(0x3a), X(0x3b), X(0x3c), X(0x3d), X(0x3e), X(0x3f),
    X(0x40), X(0x41), X(0x42), X(0x43), X(0x44), X(0x45), X(0x46), X(0x47), X(0x48), X(0x49), X(0x4a), X(0x4b), X(0x4c), X(0x4d), X(0x4e), X(0x4f),
    X(0x50), X(0x51), X(0x52), X(0x53), X(0x54), X(0x55), X(0x56), X(0x57), X(0x58), X(0x59), X(0x5a), X(0x5b), X(0x5c), X(0x5d), X(0x5e), X(0x5f),
    X(0x60), X(0x61), X(0x62), X(0x63), X(0x64), X(0x65), X(0x66), X(0x67), X(0x68), X(0x69), X(0x6a), X(0x6b), X(0x6c), X(0x6d), X(0x6e), X(0x6f),
    X(0x70), X(0x71), X(0x72), X(0x73), X(0x74), X(0x75), X(0x76), X(0x77), X(0x78), X(0x79), X(0x7a), X(0x7b), X(0x7c), X(0x7d), X(0x7e), X(0x7f),
    X(0x80), X(0x81), X(0x82), X(0x83), X(0x84), X(0x85), X(0x86), X(0x87), X(0x88), X(0x89), X(0x8a), X(0x8b), X(0x8c), X(0x8d), X(0x8e), X(0x8f),
    X(0x90), X(0x91), X(0x92), X(0x93), X(0x94), X(0x95), X(0x96), X(0x97), X(0x98), X(0x99), X(0x9a), X(0x9b), X(0x9c), X(0x9d), X(0x9e), X(0x9f),
    X(0xa0), X(0xa1), X(0xa2), X(0xa3), X(0xa4), X(0xa5), X(0xa6), X(0xa7), X(0xa8), X(0xa9), X(0xaa), X(0xab), X(0xac), X(0xad), X(0xae), X(0xaf),
    X(0xb0), X(0xb1), X(0xb2), X(0xb3), X(0xb4), X(0xb5), X(0xb6), X(0xb7), X(0xb8), X(0xb9), X(0xba), X(0xbb), X(0xbc), X(0xbd), X(0xbe), X(0xbf),
    X(0xc0), X(0xc1), X(0xc2), X(0xc3), X(0xc4), X(0xc5), X(0xc6), X(0xc7), X(0xc8), X(0xc9), X(0xca), X(0xcb), X(0xcc), X(0xcd), X(0xce), X(0xcf),
    X(0xd0), X(0xd1), X(0xd2), X(0xd3), X(0xd4), X(0xd5), X(0xd6), X(0xd7), X(0xd8), X(0xd9), X(0xda), X(0xdb), X(0xdc), X(0xdd), X(0xde), X(0xdf),
    X(0xe0), X(0xe1), X(0xe2), X(0xe3), X(0xe4), X(0xe5), X(0xe6), X(0xe7), X(0xe8), X(0xe9), X(0xea), X(0xeb), X(0xec), X(0xed), X(0xee), X(0xef),
    X(0xf0), X(0xf1), X(0xf2), X(0xf3), X(0xf4), X(0xf5), X(0xf6), X(0xf7), X(0xf8), X(0xf9), X(0xfa), X(0xfb), X(0xfc), X(0xfd), X(0xfe), X(0xff)
};

#undef X

/* Similarly, another lookup table is used to verify parity of received data.
 * This table is indexed by the 8 data bits + 1 parity bit from SCSI bus (active low)
 * Each word contains the data byte (inverted to active-high) and a bit indicating whether parity is valid.
 */
#define X(n) (\
    ((n & 0xFF) ^ 0xFF) | \
    (((PARITY(n & 0xFF) ^ (n >> 8)) & 1) << 8) \
)

const uint16_t g_scsi_parity_check_lookup[512] __attribute__((aligned(1024), section(".scratch_x.parity"))) =
{
    X(0x000), X(0x001), X(0x002), X(0x003), X(0x004), X(0x005), X(0x006), X(0x007), X(0x008), X(0x009), X(0x00a), X(0x00b), X(0x00c), X(0x00d), X(0x00e), X(0x00f),
    X(0x010), X(0x011), X(0x012), X(0x013), X(0x014), X(0x015), X(0x016), X(0x017), X(0x018), X(0x019), X(0x01a), X(0x01b), X(0x01c), X(0x01d), X(0x01e), X(0x01f),
    X(0x020), X(0x021), X(0x022), X(0x023), X(0x024), X(0x025), X(0x026), X(0x027), X(0x028), X(0x029), X(0x02a), X(0x02b), X(0x02c), X(0x02d), X(0x02e), X(0x02f),
    X(0x030), X(0x031), X(0x032), X(0x033), X(0x034), X(0x035), X(0x036), X(0x037), X(0x038), X(0x039), X(0x03a), X(0x03b), X(0x03c), X(0x03d), X(0x03e), X(0x03f),
    X(0x040), X(0x041), X(0x042), X(0x043), X(0x044), X(0x045), X(0x046), X(0x047), X(0x048), X(0x049), X(0x04a), X(0x04b), X(0x04c), X(0x04d), X(0x04e), X(0x04f),
    X(0x050), X(0x051), X(0x052), X(0x053), X(0x054), X(0x055), X(0x056), X(0x057), X(0x058), X(0x059), X(0x05a), X(0x05b), X(0x05c), X(0x05d), X(0x05e), X(0x05f),
    X(0x060), X(0x061), X(0x062), X(0x063), X(0x064), X(0x065), X(0x066), X(0x067), X(0x068), X(0x069), X(0x06a), X(0x06b), X(0x06c), X(0x06d), X(0x06e), X(0x06f),
    X(0x070), X(0x071), X(0x072), X(0x073), X(0x074), X(0x075), X(0x076), X(0x077), X(0x078), X(0x079), X(0x07a), X(0x07b), X(0x07c), X(0x07d), X(0x07e), X(0x07f),
    X(0x080), X(0x081), X(0x082), X(0x083), X(0x084), X(0x085), X(0x086), X(0x087), X(0x088), X(0x089), X(0x08a), X(0x08b), X(0x08c), X(0x08d), X(0x08e), X(0x08f),
    X(0x090), X(0x091), X(0x092), X(0x093), X(0x094), X(0x095), X(0x096), X(0x097), X(0x098), X(0x099), X(0x09a), X(0x09b), X(0x09c), X(0x09d), X(0x09e), X(0x09f),
    X(0x0a0), X(0x0a1), X(0x0a2), X(0x0a3), X(0x0a4), X(0x0a5), X(0x0a6), X(0x0a7), X(0x0a8), X(0x0a9), X(0x0aa), X(0x0ab), X(0x0ac), X(0x0ad), X(0x0ae), X(0x0af),
    X(0x0b0), X(0x0b1), X(0x0b2), X(0x0b3), X(0x0b4), X(0x0b5), X(0x0b6), X(0x0b7), X(0x0b8), X(0x0b9), X(0x0ba), X(0x0bb), X(0x0bc), X(0x0bd), X(0x0be), X(0x0bf),
    X(0x0c0), X(0x0c1), X(0x0c2), X(0x0c3), X(0x0c4), X(0x0c5), X(0x0c6), X(0x0c7), X(0x0c8), X(0x0c9), X(0x0ca), X(0x0cb), X(0x0cc), X(0x0cd), X(0x0ce), X(0x0cf),
    X(0x0d0), X(0x0d1), X(0x0d2), X(0x0d3), X(0x0d4), X(0x0d5), X(0x0d6), X(0x0d7), X(0x0d8), X(0x0d9), X(0x0da), X(0x0db), X(0x0dc), X(0x0dd), X(0x0de), X(0x0df),
    X(0x0e0), X(0x0e1), X(0x0e2), X(0x0e3), X(0x0e4), X(0x0e5), X(0x0e6), X(0x0e7), X(0x0e8), X(0x0e9), X(0x0ea), X(0x0eb), X(0x0ec), X(0x0ed), X(0x0ee), X(0x0ef),
    X(0x0f0), X(0x0f1), X(0x0f2), X(0x0f3), X(0x0f4), X(0x0f5), X(0x0f6), X(0x0f7), X(0x0f8), X(0x0f9), X(0x0fa), X(0x0fb), X(0x0fc), X(0x0fd), X(0x0fe), X(0x0ff),
    X(0x100), X(0x101), X(0x102), X(0x103), X(0x104), X(0x105), X(0x106), X(0x107), X(0x108), X(0x109), X(0x10a), X(0x10b), X(0x10c), X(0x10d), X(0x10e), X(0x10f),
    X(0x110), X(0x111), X(0x112), X(0x113), X(0x114), X(0x115), X(0x116), X(0x117), X(0x118), X(0x119), X(0x11a), X(0x11b), X(0x11c), X(0x11d), X(0x11e), X(0x11f),
    X(0x120), X(0x121), X(0x122), X(0x123), X(0x124), X(0x125), X(0x126), X(0x127), X(0x128), X(0x129), X(0x12a), X(0x12b), X(0x12c), X(0x12d), X(0x12e), X(0x12f),
    X(0x130), X(0x131), X(0x132), X(0x133), X(0x134), X(0x135), X(0x136), X(0x137), X(0x138), X(0x139), X(0x13a), X(0x13b), X(0x13c), X(0x13d), X(0x13e), X(0x13f),
    X(0x140), X(0x141), X(0x142), X(0x143), X(0x144), X(0x145), X(0x146), X(0x147), X(0x148), X(0x149), X(0x14a), X(0x14b), X(0x14c), X(0x14d), X(0x14e), X(0x14f),
    X(0x150), X(0x151), X(0x152), X(0x153), X(0x154), X(0x155), X(0x156), X(0x157), X(0x158), X(0x159), X(0x15a), X(0x15b), X(0x15c), X(0x15d), X(0x15e), X(0x15f),
    X(0x160), X(0x161), X(0x162), X(0x163), X(0x164), X(0x165), X(0x166), X(0x167), X(0x168), X(0x169), X(0x16a), X(0x16b), X(0x16c), X(0x16d), X(0x16e), X(0x16f),
    X(0x170), X(0x171), X(0x172), X(0x173), X(0x174), X(0x175), X(0x176), X(0x177), X(0x178), X(0x179), X(0x17a), X(0x17b), X(0x17c), X(0x17d), X(0x17e), X(0x17f),
    X(0x180), X(0x181), X(0x182), X(0x183), X(0x184), X(0x185), X(0x186), X(0x187), X(0x188), X(0x189), X(0x18a), X(0x18b), X(0x18c), X(0x18d), X(0x18e), X(0x18f),
    X(0x190), X(0x191), X(0x192), X(0x193), X(0x194), X(0x195), X(0x196), X(0x197), X(0x198), X(0x199), X(0x19a), X(0x19b), X(0x19c), X(0x19d), X(0x19e), X(0x19f),
    X(0x1a0), X(0x1a1), X(0x1a2), X(0x1a3), X(0x1a4), X(0x1a5), X(0x1a6), X(0x1a7), X(0x1a8), X(0x1a9), X(0x1aa), X(0x1ab), X(0x1ac), X(0x1ad), X(0x1ae), X(0x1af),
    X(0x1b0), X(0x1b1), X(0x1b2), X(0x1b3), X(0x1b4), X(0x1b5), X(0x1b6), X(0x1b7), X(0x1b8), X(0x1b9), X(0x1ba), X(0x1bb), X(0x1bc), X(0x1bd), X(0x1be), X(0x1bf),
    X(0x1c0), X(0x1c1), X(0x1c2), X(0x1c3), X(0x1c4), X(0x1c5), X(0x1c6), X(0x1c7), X(0x1c8), X(0x1c9), X(0x1ca), X(0x1cb), X(0x1cc), X(0x1cd), X(0x1ce), X(0x1cf),
    X(0x1d0), X(0x1d1), X(0x1d2), X(0x1d3), X(0x1d4), X(0x1d5), X(0x1d6), X(0x1d7), X(0x1d8), X(0x1d9), X(0x1da), X(0x1db), X(0x1dc), X(0x1dd), X(0x1de), X(0x1df),
    X(0x1e0), X(0x1e1), X(0x1e2), X(0x1e3), X(0x1e4), X(0x1e5), X(0x1e6), X(0x1e7), X(0x1e8), X(0x1e9), X(0x1ea), X(0x1eb), X(0x1ec), X(0x1ed), X(0x1ee), X(0x1ef),
    X(0x1f0), X(0x1f1), X(0x1f2), X(0x1f3), X(0x1f4), X(0x1f5), X(0x1f6), X(0x1f7), X(0x1f8), X(0x1f9), X(0x1fa), X(0x1fb), X(0x1fc), X(0x1fd), X(0x1fe), X(0x1ff),
};

#undef X

#endif

#ifdef PLATFORM_MASS_STORAGE
static inline uint32_t get_cow_enabled_bit()
{
    return g_cow_button_state ? REBOOT_ENABLE_COW_BIT : 0;
}
static usb_input_type_t serial_menu(menu_context_t context)
{
#ifndef PIO_FRAMEWORK_ARDUINO_NO_USB

    if (!usb_serial_connected()) return USB_INPUT_NONE;

    if (platform_msc_lock_get()) return USB_INPUT_NONE; // Avoid re-entrant USB events

    // Capture reboot key sequence
    static usb_input_type_t input_type = USB_INPUT_NONE;
    
    volatile uint32_t* scratch0 = (uint32_t *)(WATCHDOG_BASE + WATCHDOG_SCRATCH0_OFFSET);
    volatile uint32_t* scratch1 = (uint32_t *)(WATCHDOG_BASE + WATCHDOG_SCRATCH1_OFFSET);
    
    int32_t available = Serial.available();
    bool yes_keyed = false;
    bool match_keyed = true;
    bool ignore_key = false;
    if(available > 0)
    {
        int32_t read = Serial.read();

        // Route to the media submenu while it is active
        if (serialMediaMenuActive())
        {
            serialMediaMenuProcess((char)read);
            return USB_INPUT_NONE;
        }

        // Route to the erase submenu while it is active
        if (serialEraseMenuActive())
        {
            serialEraseMenuProcess((char)read);
            return USB_INPUT_NONE;
        }

        // Route to the device info submenu while it is active
        if (serialDeviceMenuActive())
        {
            serialDeviceMenuProcess((char)read);
            return USB_INPUT_NONE;
        }

        switch((char) read)
        {
            case 'X':
            case 'x':
                if (context ==  MENU_CONTEXT_TARGET_MSC)
                    input_type = USB_INPUT_EXIT_MSC;
                else
                    match_keyed = false;
                break;
            case 'R':
            case 'r':
                input_type = USB_INPUT_REBOOT;
                break;
            case 'S':
            case 's':
                input_type = USB_INPUT_REBOOT_MSC;
                break;
            case 'I':
            case 'i':
                input_type = USB_INPUT_REBOOT_IMAGES_MSC;
                break;
            case 'U':
            case 'u':
                input_type = USB_INPUT_REBOOT_UF2;
                break;
            case 'D':
            case 'd':
                input_type = USB_INPUT_TOGGLE_DEBUG;
                break;
            case 'L':
            case 'l':
                input_type = USB_INPUT_LOG_TO_SD;
                break;
            case '1':
                if (context ==  MENU_CONTEXT_TARGET_MAIN && (g_enabled_eject_buttons & 1 || g_enabled_cow_buttons & 1))
                    input_type = USB_INPUT_BUTTON_1;
                else
                    match_keyed = false;
                break;
            case '2':
                if (context ==  MENU_CONTEXT_TARGET_MAIN && (g_enabled_eject_buttons & 2 || g_enabled_cow_buttons & 2))
                    input_type = USB_INPUT_BUTTON_2;
                else
                    match_keyed = false;
                break;
                break;
            case '3':
                if (context ==  MENU_CONTEXT_TARGET_MAIN && (g_enabled_eject_buttons & 4 || g_enabled_cow_buttons & 4))
                    input_type = USB_INPUT_BUTTON_3;
                else
                    match_keyed = false;
                break;
            case '4':
                if (context ==  MENU_CONTEXT_TARGET_MAIN && (g_enabled_eject_buttons & 8 || g_enabled_cow_buttons & 8))
                    input_type = USB_INPUT_BUTTON_4;
                else
                    match_keyed = false;
                break;
            case 'M':
            case 'm':
                if (context ==  MENU_CONTEXT_TARGET_MAIN)
                    input_type = USB_INPUT_MEDIA_SUBMENU;
                else
                    match_keyed = false;
                break;
            case 'T':
            case 't':
                if (context ==  MENU_CONTEXT_TARGET_MAIN)
                    input_type = USB_INPUT_ERASE_SD_CARD;
                else
                    match_keyed = false;
                break;
            case 'C':
            case 'c':
                if (context ==  MENU_CONTEXT_TARGET_MAIN)
                    input_type = USB_INPUT_SD_TRIMCHECK;
                else
                    match_keyed = false;
                break;
            case 'V':
            case 'v':
                if (context ==  MENU_CONTEXT_TARGET_MAIN)
                    input_type = USB_INPUT_DEVICE_SUBMENU;
                else
                    match_keyed = false;
                break;
            case 'Y':
            case 'y':
                yes_keyed = true;
                break;
            case '\n':
                ignore_key = true;
                break;
            default:
                match_keyed = false;
        }
        if (ignore_key)
            return USB_INPUT_NONE;

        if (!match_keyed)
        {
            input_type = USB_INPUT_NONE;
            *scratch0 = 0;
            logmsg(
                "\r\n"                
                "  Available ZuluSCSI (",g_log_short_firmwareversion,") Console Commands:\r\n"
                "  ===================================================\r\n"
                , context == MENU_CONTEXT_TARGET_MSC ?
                "    'x' - exit from mass storage mode, eject USB drive(s)\r\n" : 
                ""
                ,
                "    'r' - reboot device normally\r\n"
                "    's' - reboot with SD card as USB drive\r\n"
                "    'i' - reboot with images presented as USB drives\r\n"
                "    'u' - reboot into the UF2 bootloader\r\n"
                "    'l' - toggle logging to the SD Card, currently ", g_log_to_sd ? "on" : "off", "\r\n",
                "    'd' - toggle all debug logging, currently ", g_log_debug ? "on" : "off", "\r\n",
                (context == MENU_CONTEXT_TARGET_MAIN && g_enabled_eject_buttons & 1)   ? "    '1' - push function button 1 (eject, switch image)\r\n" : "",
                (context == MENU_CONTEXT_TARGET_MAIN && g_enabled_cow_buttons & 1)     ? "    '1' - push function button 1 (cow init, currently " : "", (g_enabled_cow_buttons & 1) ? ((g_cow_button_state & 1) ? "enabled)\r\n" : "disabled)\r\n") : "",
                (context == MENU_CONTEXT_TARGET_MAIN && g_enabled_eject_buttons & 2)   ? "    '2' - push function button 2 (eject, switch image)\r\n" : "",
                (context == MENU_CONTEXT_TARGET_MAIN && g_enabled_cow_buttons & 2)     ? "    '2' - push function button 2 (cow init, currently ": "",  (g_enabled_cow_buttons & 2) ? ((g_cow_button_state & 2) ? "enabled)\r\n)\r\n" : "disabled)\r\n") : "",
                (context == MENU_CONTEXT_TARGET_MAIN && g_enabled_eject_buttons & 4)   ? "    '3' - push function button 3 (eject, switch image)\r\n" : "",
                (context == MENU_CONTEXT_TARGET_MAIN && g_enabled_cow_buttons & 4)     ? "    '3' - push function button 3 (cow init, currently ": "", (g_enabled_cow_buttons & 4) ? ((g_cow_button_state & 4) ? "enabled)\r\n" : "disabled)\r\n") : "",
                (context == MENU_CONTEXT_TARGET_MAIN && g_enabled_eject_buttons & 8)   ? "    '4' - push function button 4 (eject, switch image)\r\n" : "",
                (context == MENU_CONTEXT_TARGET_MAIN && g_enabled_cow_buttons & 8)     ? "    '4' - push function button 4 (cow init, currently ": "", (g_enabled_cow_buttons & 8) ? ((g_cow_button_state & 8) ? "enabled)\r\n" : "disabled)\r\n") : "",

                (context == MENU_CONTEXT_TARGET_MAIN) ? "    'm' - media management (image select, eject, insert)\r\n" : "",
                (context == MENU_CONTEXT_TARGET_MAIN) ? "    'v' - device info and transfer throughput\r\n" : "",
                (context == MENU_CONTEXT_TARGET_MAIN) ? "    'c' - check how the SD card handles erase (TRIM), uses a temporary file\r\n" : "",
                (context == MENU_CONTEXT_TARGET_MAIN) ? "    't' - erase (TRIM) entire SD card -- DESTROYS ALL DATA\r\n" : ""
                "  press 'y' after a command to confirm and execute"
            );
        }
        else if (yes_keyed)
        {
            *scratch0 = 0;
            switch (input_type)
            {
                case USB_INPUT_REBOOT:
                    logmsg("Rebooting");
                    g_rebooting = true;
                    break;
                case USB_INPUT_REBOOT_MSC:
                    logmsg("Rebooting and exposing SD card as a USB drive");
                    *scratch0 = REBOOT_INTO_MASS_STORAGE_MAGIC_NUM;
                    g_rebooting = true;
                    break;
                case USB_INPUT_REBOOT_IMAGES_MSC:
                    logmsg("Rebooting and exposing image files as USB drives");
                    *scratch0 = REBOOT_INTO_MASS_STORAGE_IMAGES_MAGIC_NUM;
                    g_rebooting = true;
                    break;
                case USB_INPUT_REBOOT_UF2:
                    logmsg("Rebooting into UF2 mode");
                    g_uf2_mode = true;
                    g_rebooting = true;
                    break;
                case USB_INPUT_TOGGLE_DEBUG:
                    g_log_debug = !g_log_debug;
                    logmsg("Turning debug logging ", g_log_debug ? "on" : "off");
                    break;
                case USB_INPUT_LOG_TO_SD:
                    g_log_to_sd = !g_log_to_sd;
                    logmsg("Turning logging to SD card ", g_log_to_sd ? "on" : "off");
                    break;
                case USB_INPUT_EXIT_MSC:
                    break;
                case USB_INPUT_BUTTON_1:
                    if (g_enabled_eject_buttons & 1)
                    {
                        logmsg("Ejecting/switching image for function button 1");
                        g_console_buttons |= 1;
                    }
                    else if (g_enabled_cow_buttons & 1)
                    {
                        logmsg((g_cow_button_state & 1) ? "Disabling" : "Enabling", " cow init on function button 1");
                        g_cow_button_state ^= 1;
                    }
                    break;
                case USB_INPUT_BUTTON_2:
                    if (g_enabled_eject_buttons & 2)
                    {
                        logmsg("Ejecting/switching image for function button 2");
                        g_console_buttons |= 2;
                    }
                    else if (g_enabled_cow_buttons & 2)
                    {
                        logmsg((g_cow_button_state & 2) ? "Disabling" : "Enabling", " cow init on function button 2");
                        g_cow_button_state ^= 2;
                    }
                    break;
                case USB_INPUT_BUTTON_3:
                    if (g_enabled_eject_buttons & 4)
                    {
                        logmsg("Ejecting/switching image for function button 3");
                        g_console_buttons |= 4;
                    }
                    else if (g_enabled_cow_buttons & 4)
                    {
                        logmsg((g_cow_button_state & 4) ? "Disabling" : "Enabling", " cow init on function button 3");
                        g_cow_button_state ^= 4;
                    }
                    break;
                case USB_INPUT_BUTTON_4:
                    if (g_enabled_eject_buttons & 8)
                    {
                        logmsg("Ejecting/switching image for function button 4");
                        g_console_buttons |= 8;
                    }
                    else if (g_enabled_cow_buttons & 8)
                    {
                        logmsg((g_cow_button_state & 8) ? "Disabling" : "Enabling", " cow init on function button 4");
                        g_cow_button_state ^= 8;
                    }
                    break;
                case USB_INPUT_MEDIA_SUBMENU:
                    serialMediaMenuEnter();
                    break;
                case USB_INPUT_ERASE_SD_CARD:
                    serialEraseMenuEnter();
                    break;
                case USB_INPUT_SD_TRIMCHECK:
                    sdTrimCheckRun();
                    break;
                case USB_INPUT_DEVICE_SUBMENU:
                    serialDeviceMenuEnter();
                    break;
                default:
                    input_type = USB_INPUT_NONE;
            }

            if (get_cow_enabled_bit())
            {
                *scratch0 |= get_cow_enabled_bit();
                *scratch1 &= ~REBOOT_COW_BUTTON_STATE_MASK;
                *scratch1 |= g_cow_button_state; 
            }

            usb_input_type_t return_type = input_type;
            input_type = USB_INPUT_NONE;
            return return_type;
        }
        else
        {
            switch (input_type)
            {
                case USB_INPUT_REBOOT:
                    logmsg("Basic reboot requested, press 'y' to engage or any key to clear");
                    break;
                case USB_INPUT_REBOOT_MSC:
                    logmsg("Boot into SD card as USB drive requested, press 'y' to engage or any key to clear");
                    break;
                case USB_INPUT_REBOOT_IMAGES_MSC:
                    logmsg("Boot into all images as USB drives requested, press 'y' to engage or any key to clear");
                    break;
                case USB_INPUT_REBOOT_UF2:
                    logmsg("Boot into the UF2 bootloader, press 'y' to engage or any key to clear");
                    break;
                case USB_INPUT_TOGGLE_DEBUG:
                    logmsg("Turn debug ", g_log_debug ? "off" : "on", ", press 'y' to engage or any key to clear");
                    break;
                case USB_INPUT_LOG_TO_SD:
                    logmsg("Turn logging to SD Card ", g_log_to_sd ? "off" : "on", ", press 'y' to engage or any key to clear");
                    break;
                case USB_INPUT_EXIT_MSC:
                    logmsg("Exit mass storage mode, press 'y' to engage or any key to clear");
                    break;
                case USB_INPUT_BUTTON_1:
                    if (g_enabled_eject_buttons & 1)
                    {
                        logmsg("Push function button 1, press 'y' to engage or any key to clear");
                    }
                    else if (g_enabled_cow_buttons & 1)
                    {
                        logmsg(g_cow_button_state & 1 ? "Disable" : "Enable", " cow init on function button 1, press 'y' to engage or any key to clear");
                    }
                    break;
                case USB_INPUT_BUTTON_2:
                    if (g_enabled_eject_buttons & 2)
                    {
                        logmsg("Push function button 2, press 'y' to engage or any key to clear");
                    }
                    else if (g_enabled_cow_buttons & 2)
                    {
                        logmsg(g_cow_button_state & 2 ? "Disable" : "Enable", " cow init on function button 2, press 'y' to engage or any key to clear");
                    }
                    break;
                case USB_INPUT_BUTTON_3:
                    if (g_enabled_eject_buttons & 4)
                    {
                        logmsg("Push function button 3, press 'y' to engage or any key to clear");
                    }
                    else if (g_enabled_cow_buttons & 4)
                    {
                        logmsg(g_cow_button_state & 4 ? "Disable" : "Enable", " cow init on function button 3, press 'y' to engage or any key to clear");
                    }
                    break;
                case USB_INPUT_ERASE_SD_CARD:
                    logmsg("Erase (TRIM) entire SD card requested, press 'y' to engage or any key to clear");
                    break;
                case USB_INPUT_SD_TRIMCHECK:
                    logmsg("SD card erase (TRIM) check requested, the SCSI bus is not serviced meanwhile, press 'y' to engage or any key to clear");
                    break;
                case USB_INPUT_MEDIA_SUBMENU:
                    logmsg("Enter media management submenu, press 'y' to engage or any key to clear");
                    break;
                case USB_INPUT_DEVICE_SUBMENU:
                    logmsg("Enter device info and throughput submenu, press 'y' to engage or any key to clear");
                    break;
                default:
                    input_type = USB_INPUT_NONE;
            }
        }
    }
    #endif // PIO_FRAMEWORK_ARDUINO_NO_USB
    return USB_INPUT_NONE;
}
#endif // PLATFORM_MASS_STORAGE
} /* extern "C" */

#ifdef PLATFORM_MASS_STORAGE
bool platform_stop_msc()
{
    usb_input_type_t input = serial_menu(MENU_CONTEXT_TARGET_MSC);
    if (input == USB_INPUT_EXIT_MSC || g_rebooting)
    {
        logmsg("Exiting mass storage");
        return true;
    }
    return false;

}
#endif // PLATFORM_MASS_STORAGE


#ifdef SD_USE_SDIO
// These functions are not used for SDIO mode but are needed to avoid build error.
void sdCsInit(SdCsPin_t pin) {}
void sdCsWrite(SdCsPin_t pin, bool level) {}

// SDIO configuration for main program
SdioConfig g_sd_sdio_config(DMA_SDIO);

#ifdef SD_USE_RP2350_SDIO
void platform_set_sd_callback(sd_callback_t func, const uint8_t *buffer)
{
    rp2350_sdio_sdfat_set_callback(func, buffer);
}

void platform_set_sd_write_buffering(bool enable)
{
    rp2350_sdio_sdfat_set_write_buffering(enable);
}

uint32_t platform_get_sd_write_buffer_failures()
{
    return rp2350_sdio_sdfat_get_write_buffer_failures();
}
#endif
#endif

/*****************************************/
/* SD card initialization                */
/*****************************************/

#ifdef SD_USE_RP2350_SDIO
// Maximum speed the SDIO driver uses when it initializes the SD card
static rp2350_sdio_mode_t g_sd_max_speed = SDIO_STANDARD;

static rp2350_sdio_mode_t sd_max_speed_callback()
{
    return g_sd_max_speed;
}

// Convert an SdMaxSpeed value to an SDIO mode, returns false if it is not recognized
static bool parse_sd_max_speed(const char *value, rp2350_sdio_mode_t *mode)
{
    if (strcasecmp(value, "20MHz") == 0)
    {   
        *mode = SDIO_MMC;
    }
    else if (strcasecmp(value, "Standard") == 0)
    {
        *mode = SDIO_STANDARD;
    }
    else if (strcasecmp(value, "HighSpeed") == 0)
    {
        *mode = SDIO_HIGHSPEED;
    }
    else if (strcasecmp(value, "HighSpeedOC") == 0)
    {
        *mode = SDIO_HIGHSPEED_OVERCLOCK;
    }
    else
    {
        return false;
    }
    return true;
}
#endif

bool platform_sd_card_init()
{
#ifdef SD_USE_RP2350_SDIO
    // Mount the SD card at standard speed first so the config file can be read reliably
    g_sd_max_speed = SDIO_STANDARD;
    rp2350_sdio_set_max_speed_callback(sd_max_speed_callback);
    bool mounted = SD.begin(SD_CONFIG);

    if (!mounted && (!SD.card() || SD.sdErrorCode() != 0))
    {
        // No usable SD card, so there is nothing to remount.
        // Restore the default speed selection for the next attempt.
        rp2350_sdio_set_max_speed_callback(NULL);
        return false;
    }

    char value[32] = "";
    if (mounted)
    {
        ini_gets("SCSI", "SdMaxSpeed", "", value, sizeof(value), CONFIGFILE);
    }

    rp2350_sdio_mode_t mode;
    if (value[0] != '\0' && parse_sd_max_speed(value, &mode))
    {
        logmsg("SdMaxSpeed = ", value, ", setting the SD card maximum speed");
        g_sd_max_speed = mode;
    }
    else
    {
        if (value[0] != '\0')
        {
            logmsg("WARNING: unknown SdMaxSpeed '", value, "' in ", CONFIGFILE,
                   ", valid values are 20MHz, Standard, HighSpeed and HighSpeedOC. Using the default SD card speed");
        }
        rp2350_sdio_set_max_speed_callback(NULL);
    }

    // Reinitialize the SD card at the selected speed
    return SD.begin(SD_CONFIG);
#else
    return SD.begin(SD_CONFIG);
#endif
}
