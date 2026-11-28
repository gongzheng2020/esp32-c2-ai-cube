#pragma once

#include <stdbool.h>

/** 用软件 I2C 初始化 MPU6500，成功返回 true */
bool mpu6500_init(int sda_gpio, int scl_gpio);

/** 读三轴加速度（单位 g），失败返回 false */
bool mpu6500_read_accel(float out[3]);
