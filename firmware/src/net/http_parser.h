#pragma once
#include "app_state.h"

void parse_state_line(AppState &st, char *line);
void parse_pc_line(AppState &st, char *line);
void parse_now_line(AppState &st, char *line, uint32_t now_ms);
void parse_comms_line(AppState &st, char *line);
void parse_clip_line(AppState &st, char *line);
void parse_pin_line(AppState &st, char *line);
void parse_news_line(AppState &st, char *line);
void parse_radar_line(AppState &st, char *line);
void parse_stock_line(AppState &st, char *line);
