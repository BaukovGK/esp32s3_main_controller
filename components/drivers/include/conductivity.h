/**
 * @file conductivity.h
 * @brief Драйвер промышленных кондуктометров СЛ21-201-100Т и СЛ21-101-100Т (3 канала)
 *
 * В установке используются 3 кондуктометрических датчика модификации -100Т:
 *   - slave 10 (MB_ADDR_SL21_201, СЛ21-201-100Т, 2-канальный):
 *       X1, t1 → COND_CH_FEED   (σ1: исходная питательная вода)
 *       X2, t2 → COND_CH_PERM1  (σ2: пермеат 1-й ступени)
 *   - slave 11 (MB_ADDR_SL21_101, СЛ21-101-100Т, 1-канальный):
 *       X1, t1 → COND_CH_PERM2  (σ3: товарный пермеат 2-й ступени)
 */
#pragma once

#include "esp_err.h"
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define COND_CHANNEL_COUNT  3

#define COND_CH_FEED    0   /* slave 10 X1: исходная вода (σ1) */
#define COND_CH_PERM1   1   /* slave 10 X2: пермеат 1-й ступени (σ2) */
#define COND_CH_PERM2   2   /* slave 11 X1: пермеат 2-й ступени (σ3) */

typedef struct {
    float conductivity_uS[COND_CHANNEL_COUNT];  /* µS/cm */
    float temperature_C[COND_CHANNEL_COUNT];    /* °C */
    bool  channel_ok[COND_CHANNEL_COUNT];
    bool  device10_online;
    bool  device11_online;
} conductivity_data_t;

void conductivity_init(void);
void conductivity_update(void);
void conductivity_get_data(conductivity_data_t *out);
float conductivity_get_value(uint8_t ch);

#ifdef __cplusplus
}
#endif
