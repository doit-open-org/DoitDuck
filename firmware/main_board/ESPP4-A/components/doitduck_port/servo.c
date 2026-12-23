#include "board_port.h"
#include "bus.h"

#include "driver/uart.h"

#define SERVO_UART UART_NUM_1

int servo_start(void)
{
    const uart_config_t config = {
        .baud_rate = 1000000, .data_bits = UART_DATA_8_BITS, .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1, .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    if (uart_param_config(SERVO_UART, &config) != ESP_OK ||
        uart_set_pin(SERVO_UART, 49, 50, 51, UART_PIN_NO_CHANGE) != ESP_OK ||
        uart_driver_install(SERVO_UART, 1024, 0, 0, NULL, 0) != ESP_OK ||
        uart_set_line_inverse(SERVO_UART, UART_SIGNAL_RTS_INV) != ESP_OK ||
        uart_set_mode(SERVO_UART, UART_MODE_RS485_HALF_DUPLEX) != ESP_OK ||
        uart_set_rx_timeout(SERVO_UART, 2) != ESP_OK) return -1;
    return 0;
}

void bus_write(const uint8_t *data, int len)
{
    uart_write_bytes(SERVO_UART, data, len);
    uart_wait_tx_done(SERVO_UART, pdMS_TO_TICKS(10));
}

int bus_read(uint8_t *data, int size, double timeout)
{
    if (uart_read_bytes(SERVO_UART, data, 1, (TickType_t)(timeout * configTICK_RATE_HZ) + 1) != 1) return 0;
    const int n = uart_read_bytes(SERVO_UART, data + 1, size - 1, 0);
    return n > 0 ? n + 1 : 1;
}

void bus_flush_input(void)
{
    uart_flush_input(SERVO_UART);
}
