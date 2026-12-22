/**
 ******************************************************************************
 * @file    test_data_model.c
 * @brief   监测数据模型主机回归
 * @details 检查输入参数、字段转换及错误返回。
 *
 * @author  机械人的嵌入式之路
 * @date    2026.10.30
 *
 * @copyright Copyright (c) 2026 机械人的嵌入式之路
 *            All rights reserved.
 *
 * @warning 本项目已申请计算机软件著作权登记。
 *          仅供已获授权的用户个人学习、研究与技术交流。
 *          请尊重原创成果，未经许可不得擅自传播
 *          或用于其他未经授权的商业用途，侵权必究。
 *
 ******************************************************************************
 */
#include "gw_data_model.h"

#include <stdio.h>

static int expect_status(const char *name, gw_status_t actual, gw_status_t expected)
{
    if (actual != expected) {
        printf("FAIL %s: actual=%d expected=%d\n", name, (int)actual, (int)expected);
        return 1;
    }
    return 0;
}

static int expect_i32(const char *name, int32_t actual, int32_t expected)
{
    if (actual != expected) {
        printf("FAIL %s: actual=%ld expected=%ld\n", name, (long)actual, (long)expected);
        return 1;
    }
    return 0;
}

int main(void)
{
    int failures = 0;
    gw_measurement_t measurement;

    failures += expect_status("valid measurement",
                              gw_measurement_make(GW_SENSOR_KIND_DHT11,
                                                  GW_VALUE_TEMPERATURE_CENTI_C,
                                                  2534,
                                                  7,
                                                  123456,
                                                  100,
                                                  &measurement),
                              GW_OK);
    failures += expect_i32("measurement value", measurement.value, 2534);
    failures += expect_i32("measurement sequence", (int32_t)measurement.sequence, 7);

    failures += expect_status("null output",
                              gw_measurement_make(GW_SENSOR_KIND_DHT11,
                                                  GW_VALUE_TEMPERATURE_CENTI_C,
                                                  0,
                                                  0,
                                                  0,
                                                  100,
                                                  0),
                              GW_ERR_INVALID_ARG);
    failures += expect_status("bad quality",
                              gw_measurement_make(GW_SENSOR_KIND_DHT11,
                                                  GW_VALUE_RELATIVE_HUMIDITY_CENTI_PERCENT,
                                                  0,
                                                  0,
                                                  0,
                                                  101,
                                                  &measurement),
                              GW_ERR_INVALID_ARG);

    if (failures == 0) {
        puts("PASS pc data model tests");
        return 0;
    }

    printf("FAIL %d data model test(s)\n", failures);
    return 1;
}

