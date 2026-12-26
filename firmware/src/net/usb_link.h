#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "app_state.h"

void usb_link_init(void);
bool usb_link_is_active(void);
bool usb_link_poll_handshake(void);
void usb_link_send_hello(void);

bool usb_fetch_state(AppState &scratch, bool pc_view);
bool usb_fetch_pc(void);
bool usb_fetch_now(void);
bool usb_fetch_radar(AppState &scratch);
bool usb_fetch_news(AppState &scratch, uint8_t cat);
bool usb_fetch_stock_detail(AppState &scratch, const char *sym, uint8_t range);
bool usb_fetch_comms(AppState &scratch);
bool usb_fetch_clip(AppState &scratch);
bool usb_fetch_pin(AppState &scratch);
bool usb_post_simple(const char *path);
