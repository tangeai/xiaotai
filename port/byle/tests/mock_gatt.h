// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

#define BT_BTSTACK_LE 4
#define STACK_MODULES_IS_SUPPORT(bit) (modules & (bit))
extern int modules, config_le_gatt_server_num;
#define HCI_EVENT_PACKET 4
#define HCI_EVENT_DISCONNECTION_COMPLETE 5
#define HCI_EVENT_LE_META 0x3e
#define HCI_SUBEVENT_LE_CONNECTION_COMPLETE 1
#define HCI_SUBEVENT_LE_ENHANCED_CONNECTION_COMPLETE 10
#define ATT_TRANSACTION_MODE_NONE 0
#define ATT_PROPERTY_READ 2
#define ATT_PROPERTY_WRITE 8
#define ATT_PROPERTY_NOTIFY 16
typedef uint16_t (*att_read_callback_t)(uint16_t, uint16_t, uint16_t, uint8_t *, uint16_t);
typedef int (*att_write_callback_t)(uint16_t, uint16_t, uint16_t, uint16_t, uint8_t *, uint16_t);
typedef void (*btstack_packet_handler_t)(uint8_t, uint16_t, uint8_t *, uint16_t);
extern void *OSTCBCur[1];
#define OS_CPU_ID 0
void uCOS_ENTER_CRITICAL(void);
void uCOS_EXIT_CRITICAL(void);
uint16_t sys_timer_add(void *, void (*)(void *), uint32_t);
void sys_timer_del(uint16_t);
void att_server_init(const uint8_t *, att_read_callback_t, att_write_callback_t);
void hci_event_callback_set(btstack_packet_handler_t);
int att_server_notify(uint16_t, uint16_t, uint8_t *, uint16_t);
