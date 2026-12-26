// SPDX-License-Identifier: GPL-3.0-or-later
#include "handset.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_timer.h"
#include "esp_rom_gpio.h"
#include "soc/gpio_sig_map.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

enum { PAD = 17, PORT = UART_NUM_1, RADIO_MS = 5 }; // Grin FS-i6 SPORT, 200 Hz
static QueueHandle_t latest, replies;
static atomic_bool send_stats, inverted;
static atomic_uint byte_count;
static TaskHandle_t generator;
static atomic_bool generating;
static atomic_uint sent;

static void receive_mode(void) {
    ESP_ERROR_CHECK(gpio_set_direction(PAD,GPIO_MODE_INPUT));
    esp_rom_gpio_connect_in_signal(PAD,U1RXD_IN_IDX,inverted);
    ESP_ERROR_CHECK(gpio_set_pull_mode(PAD,inverted ? GPIO_PULLDOWN_ONLY : GPIO_PULLUP_ONLY));
}

void handset_invert(bool invert) {
    inverted = invert;
    receive_mode();
    xQueueReset(latest);
}

void handset_return(bool enabled) {
    send_stats = false;
    xQueueReset(replies);
    send_stats = enabled;
}

bool handset_fresh(input_t *in) {
    return xQueuePeek(latest,in,0) && esp_timer_get_time()-in->at <= STALE_US;
}

void handset_data(const uint8_t *msg, unsigned len) {
    // Limit automatic forwarding to standard sensor types. The longest
    // supported GPS frame is 19 bytes (475 us at 400 kbaud).
    if (!send_stats || len < 4 || len > 19 || len != msg[1]+2u) return;
    if (msg[2] != 0x02 && msg[2] != 0x08 && msg[2] != 0x1e && msg[2] != 0x14) return;
    uint8_t data[19] = {0};
    memcpy(data,msg,len);
    data[0] = 0xc8;
    xQueueOverwrite(replies,data);
}

void handset_stats(const uint8_t packet[8]) {
    uint8_t msg[14];
    crsf_stats(packet,msg);
    handset_data(msg,sizeof(msg));
}

// Only the explicit RADIO command drives the single wire, after a valid RC
// frame. Release after the stop bit.
static void reply_if_due(void) {
    uint8_t msg[19];
    if (!send_stats || !xQueueReceive(replies,msg,0)) return;
    esp_rom_gpio_connect_in_signal(GPIO_MATRIX_CONST_ONE_INPUT,U1RXD_IN_IDX,false);
    // gpio_set_direction resets the matrix output, so route the UART last.
    ESP_ERROR_CHECK(gpio_set_level(PAD,!inverted));
    ESP_ERROR_CHECK(gpio_set_direction(PAD,GPIO_MODE_INPUT_OUTPUT));
    esp_rom_gpio_connect_out_signal(PAD,U1TXD_OUT_IDX,inverted,false);
    uart_write_bytes(PORT,msg,msg[1]+2);
    uart_wait_tx_done(PORT,pdMS_TO_TICKS(2)); // one full tick exceeds the wire time
    receive_mode();
}

static void reader(void *arg) {
    parser_t parser = {0};
    input_t in;
    uint8_t bytes[RC_LEN];
    for (;;) {
        int n = uart_read_bytes(PORT,bytes,sizeof(bytes),1);
        if (n > 0) byte_count += n;
        for (int i = 0; i < n; ++i) {
            if (crsf_push(&parser,bytes[i],&in.rc)) {
                in.at = esp_timer_get_time();
                xQueueOverwrite(latest,&in);
                if (i == n-1) reply_if_due();
            }
        }
    }
}

// Bytes from scripts/board_test.py frame([endpoint,992,1811,992,1811]+[992]*11).
// Deliberately high CH3 and CH5 exercise the outgoing bench clamps.
static const uint8_t vectors[2][RC_LEN] = {
    {0xee,0x18,0x16,0xac,0x00,0xdf,0xc4,0xc1,0x37,0x71,0xf0,0x81,0x0f,0x7c,0xe0,0x03,0x1f,0xf8,0xc0,0x07,0x3e,0xf0,0x81,0x0f,0x7c,0x6f},
    {0xee,0x18,0x16,0x13,0x07,0xdf,0xc4,0xc1,0x37,0x71,0xf0,0x81,0x0f,0x7c,0xe0,0x03,0x1f,0xf8,0xc0,0x07,0x3e,0xf0,0x81,0x0f,0x7c,0xeb}
};

static void simulator(void *arg) {
    for (;;) {
        unsigned blocks = ulTaskNotifyTake(pdTRUE,portMAX_DELAY);
        TickType_t tick = xTaskGetTickCount();
        const unsigned block = 80*4*SLOT_US/(RADIO_MS*1000);
        for (unsigned n=0; generating && n < blocks*block; ++n) {
            uart_write_bytes(PORT,vectors[(n/block)&1],RC_LEN);
            ++sent;
            xTaskDelayUntil(&tick,pdMS_TO_TICKS(RADIO_MS));
        }
        generating = false;
    }
}

void fixture_start(bool drop) {
    ESP_ERROR_CHECK(uart_set_loop_back(PORT,true));
    vTaskDelay(2);
    xQueueReset(latest);
    sent = 0;
    generating = true;
    xTaskNotify(generator,drop ? 1 : 3,eSetValueWithOverwrite);
    input_t in;
    xQueuePeek(latest,&in,pdMS_TO_TICKS(RADIO_MS*2));
}

void fixture_stop(void) {
    // Let the generator finish the final period, or stop on an early failure.
    generating = false;
    vTaskDelay(pdMS_TO_TICKS(RADIO_MS+1));
    ESP_ERROR_CHECK(uart_set_loop_back(PORT,false));
    xQueueReset(latest);
    printf("FIXTURE sent=%u\n",atomic_load(&sent));
}

void fixture_once(const uint8_t *bytes) {
    ESP_ERROR_CHECK(uart_set_loop_back(PORT,true));
    vTaskDelay(2);
    unsigned before = byte_count;
    int n = uart_write_bytes(PORT,bytes,RC_LEN);
    ESP_ERROR_CHECK(uart_wait_tx_done(PORT,portMAX_DELAY));
    vTaskDelay(2);
    ESP_ERROR_CHECK(uart_set_loop_back(PORT,false));
    printf("LOOP %d %u\n",n,byte_count-before);
}

static void configure_uart(uart_port_t port) {
    uart_config_t cfg = {.baud_rate=400000, .data_bits=UART_DATA_8_BITS,
        .parity=UART_PARITY_DISABLE, .stop_bits=UART_STOP_BITS_1,
        .flow_ctrl=UART_HW_FLOWCTRL_DISABLE, .source_clk=UART_SCLK_DEFAULT};
    ESP_ERROR_CHECK(uart_param_config(port,&cfg));
}

#if !BENCH_RF
#include "soc/gpio_reg.h"
// Disconnected bench only. Exercise the real direction change, polarity,
// mux and release, reading the pad with a second UART instead of TX echo.
void fixture_pad(void) {
    const uint8_t sample[] = {0xc8,10,8,0,84,0,0,0,0,0,77,0xee};
    uint8_t bytes[sizeof(sample)] = {0};
    configure_uart(UART_NUM_2);
    ESP_ERROR_CHECK(uart_driver_install(UART_NUM_2,2*UART_HW_FIFO_LEN(UART_NUM_2),0,0,NULL,0));
    esp_rom_gpio_connect_in_signal(PAD,U2RXD_IN_IDX,inverted);
    // Discard edges from changing the monitor input mux. One tick is
    // longer than the entire 300 us reply.
    vTaskDelay(2);
    ESP_ERROR_CHECK(uart_flush_input(UART_NUM_2));
    handset_return(true);
    handset_data(sample,sizeof(sample));
    int64_t start = esp_timer_get_time();
    reply_if_due();
    int64_t elapsed = esp_timer_get_time()-start;
    bool released = !(REG_READ(GPIO_ENABLE_REG) & (1u << PAD));
    int n = uart_read_bytes(UART_NUM_2,bytes,sizeof(bytes),pdMS_TO_TICKS(RADIO_MS));
    handset_return(false);
    ESP_ERROR_CHECK(uart_driver_delete(UART_NUM_2));
    printf("PAD invert=%d bytes=%d match=%d released=%d us=%lld\n",
           (int)inverted,n,n==sizeof(bytes) && !memcmp(bytes,sample,sizeof(bytes)),released,elapsed);
}
#endif

void handset_init(void) {
    configure_uart(PORT);
    ESP_ERROR_CHECK(uart_set_pin(PORT,UART_PIN_NO_CHANGE,PAD,UART_PIN_NO_CHANGE,UART_PIN_NO_CHANGE));
    ESP_ERROR_CHECK(uart_driver_install(PORT,2*UART_HW_FIFO_LEN(PORT),0,0,NULL,0));
    latest = xQueueCreate(1,sizeof(input_t));
    replies = xQueueCreate(1,19);
    assert(latest && replies);
    handset_invert(true);
    BaseType_t a = xTaskCreatePinnedToCore(reader,"crsf",4096,NULL,6,NULL,0);
    BaseType_t b = xTaskCreatePinnedToCore(simulator,"fixture",3072,NULL,5,&generator,0);
    assert(a == pdPASS && b == pdPASS);
}
