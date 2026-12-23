#include "p4_wireless.h"

#include <pthread.h>
#include <string.h>

#include "nimble/hci_common.h"

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static p4_wireless_hci_rx_cb_t receiver;
static int transport_open;

esp_err_t __real_p4_wireless_hci_open(p4_wireless_hci_rx_cb_t rx_cb);

static void receive(uint8_t type, uint8_t *data, uint16_t len)
{
    pthread_mutex_lock(&lock);
    if (receiver) receiver(type, data, len);
    pthread_mutex_unlock(&lock);
}

esp_err_t __wrap_p4_wireless_hci_open(p4_wireless_hci_rx_cb_t rx_cb)
{
    pthread_mutex_lock(&lock);
    receiver = rx_cb;
    pthread_mutex_unlock(&lock);
    if (transport_open) return ESP_OK;
    const esp_err_t status = __real_p4_wireless_hci_open(receive);
    transport_open = status == ESP_OK;
    return status;
}

/* p4_wireless keeps the link open. Stop delivery before NimBLE frees its receive buffers. */
void ble_transport_ll_deinit(void)
{
    pthread_mutex_lock(&lock);
    receiver = NULL;
    pthread_mutex_unlock(&lock);
}

int __real_ble_hs_hci_cmd_tx(uint16_t opcode, const void *cmd, uint8_t len, void *rsp, uint8_t rsp_len);

int __wrap_ble_hs_hci_cmd_tx(uint16_t opcode, const void *cmd, uint8_t len, void *rsp, uint8_t rsp_len)
{
    /* BluFi and HID use identity addresses. Leave controller slots for real peers
     * instead of NimBLE's all-zero placeholder for local RPA advertising. */
    static const uint8_t zero[16];
    if (opcode == BLE_HCI_OP(BLE_HCI_OGF_LE, BLE_HCI_OCF_LE_ADD_RESOLV_LIST) &&
        len == sizeof(struct ble_hci_le_add_resolv_list_cp)) {
        const struct ble_hci_le_add_resolv_list_cp *entry = cmd;
        if (!entry->peer_addr_type && !memcmp(entry->peer_id_addr, zero, sizeof entry->peer_id_addr) &&
            !memcmp(entry->peer_irk, zero, sizeof entry->peer_irk)) return 0;
    }
    if (opcode == BLE_HCI_OP(BLE_HCI_OGF_LE, BLE_HCI_OCF_LE_SET_PRIVACY_MODE) &&
        len == sizeof(struct ble_hci_le_set_privacy_mode_cp)) {
        const struct ble_hci_le_set_privacy_mode_cp *entry = cmd;
        if (!entry->peer_id_addr_type && !memcmp(entry->peer_id_addr, zero, sizeof entry->peer_id_addr)) return 0;
    }
    return __real_ble_hs_hci_cmd_tx(opcode, cmd, len, rsp, rsp_len);
}
