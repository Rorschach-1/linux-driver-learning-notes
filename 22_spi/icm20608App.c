/*
 * ============================================================================
 * 【icm20608App.c —— ICM20608 传感器测试应用程序】
 * ============================================================================
 *
 * 功能说明
 * ────────
 *   本应用读取 `/dev/icm20608` 设备节点，定时获取并打印 ICM20608 六轴传感器的
 *   三轴陀螺仪角速度、三轴加速度计加速度以及芯片内部温度，并根据量程换算为实际物理值。
 *
 * ⚠️ 返回值逻辑说明
 * ────────────────
 *   本 App 在 `read()` 之后做出了 `if (ret == 0)` 的成功判定。
 *   这是为了匹配 `icm20608.c` 驱动中硬编码的 `return 0`。
 *
 * 六轴物理量程转换计算 (基于驱动中的 ICM20608 初始化配置)
 * ──────────────────────────────────────────────────
 *   1) 🔑 【陀螺仪角速度 (Gyroscope)】：
 *      · 驱动配置量程：±2000 dps (度每秒)。
 *      · 对应灵敏度阻值：16.4 LSB / (位/dps)。
 *      · 换算公式：实际角速度 = 原始 ADC 值 / 16.4  (单位: °/S)。
 *   2) 🔑 【加速度计加速度 (Accelerometer)】：
 *      · 驱动配置量程：±16 g (重力加速度)。
 *      · 对应灵敏度阻值：2048 LSB / g。
 *      · 换算公式：实际加速度 = 原始 ADC 值 / 2048  (单位: g)。
 *   3) 🔑 【内部温度 (Temperature)】：
 *      · 换算公式（引自芯片手册）：实际温度 = (温度 ADC 原始值 - 25) / 326.8 + 25  (单位: °C)。
 *
 * 使用方法
 * ────────
 *   1. 编译 App：
 *      arm-linux-gnueabihf-gcc icm20608App.c -o icm20608App
 *   2. 加载驱动：
 *      depmod
 *      modprobe icm20608.ko (加载驱动，匹配成功后自动创建节点)
 *   3. 运行测试：
 *      ./icm20608App /dev/icm20608
 *
 * ============================================================================
 */

#include "stdio.h"
#include "unistd.h"
#include "sys/types.h"
#include "sys/stat.h"
#include "sys/ioctl.h"
#include "fcntl.h"
#include "stdlib.h"
#include "string.h"
#include <poll.h>
#include <sys/select.h>
#include <sys/time.h>
#include <signal.h>
#include <fcntl.h>

/***************************************************************
Copyright © ALIENTEK Co., Ltd. 1998-2029. All rights reserved.
文件名		: icm20608App.c
作者	  	: 左忠凯
版本	   	: V1.0
描述	   	: icm20608 设备测试 APP。
其他	   	: 无
使用方法	：./icm20608App /dev/icm20608
论坛 	   	: www.openedv.com
日志	   	: 初版V1.0 2019/9/20 左忠凯创建
***************************************************************/

/*
 * @description		: main主程序
 * @param - argc 	: argv 数组元素个数
 * @param - argv 	: 参数列表指针
 * @return 			: 0 成功; 其他 失败
 */
int main(int argc, char *argv[])
{
	int fd;
	char *filename;
	
	/* 🔑 数据接收缓冲区：包含 7 个 signed int，共 28 字节 */
	signed int databuf[7];
	
	/* 定义保存 ADC 原始整数值的变量 */
	signed int gyro_x_adc, gyro_y_adc, gyro_z_adc;
	signed int accel_x_adc, accel_y_adc, accel_z_adc;
	signed int temp_adc;

	/* 定义保存实际物理浮点数值的变量 */
	float gyro_x_act, gyro_y_act, gyro_z_act;
	float accel_x_act, accel_y_act, accel_z_act;
	float temp_act;

	int ret = 0;

	/* 校验参数数量 */
	if (argc != 2) {
		printf("Error Usage!\r\n");
		printf("Usage: %s <dev_path> (e.g. /dev/icm20608)\r\n", argv[0]);
		return -1;
	}

	filename = argv[1];
	
	/* 打开 ICM20608 字符设备文件 */
	fd = open(filename, O_RDWR);
	if(fd < 0) {
		printf("can't open file %s\r\n", filename);
		return -1;
	}

	/* 循环读取传感器数据 */
	while (1) {
		/* 🔑 向驱动读取最新的传感器打包数据 */
		ret = read(fd, databuf, sizeof(databuf));
		
		/* 🔑 校验返回值是否为 0 (代表读取成功) */
		if(ret == 0) { 			
			/* 1. 提取三轴陀螺仪原始 ADC 整数值 */
			gyro_x_adc = databuf[0];
			gyro_y_adc = databuf[1];
			gyro_z_adc = databuf[2];
			
			/* 2. 提取三轴加速度计原始 ADC 整数值 */
			accel_x_adc = databuf[3];
			accel_y_adc = databuf[4];
			accel_z_adc = databuf[5];
			
			/* 3. 提取芯片内部温度原始 ADC 整数值 */
			temp_adc = databuf[6];

			/* 🔑 4. 计算并换算实际的物理数值（除以对应量程的灵敏度阻值） */
			gyro_x_act = (float)(gyro_x_adc)  / 16.4;
			gyro_y_act = (float)(gyro_y_adc)  / 16.4;
			gyro_z_act = (float)(gyro_z_adc)  / 16.4;
			accel_x_act = (float)(accel_x_adc) / 2048;
			accel_y_act = (float)(accel_y_adc) / 2048;
			accel_z_act = (float)(accel_z_adc) / 2048;
			temp_act = ((float)(temp_adc) - 25 ) / 326.8 + 25;

			/* 打印输出原始 ADC 值与换算后的真实物理值 */
			printf("\r\n原始值:\r\n");
			printf("gx = %d, gy = %d, gz = %d\r\n", gyro_x_adc, gyro_y_adc, gyro_z_adc);
			printf("ax = %d, ay = %d, az = %d\r\n", accel_x_adc, accel_y_adc, accel_z_adc);
			printf("temp = %d\r\n", temp_adc);
			printf("实际值:");
			printf("act gx = %.2f°/S, act gy = %.2f°/S, act gz = %.2f°/S\r\n", gyro_x_act, gyro_y_act, gyro_z_act);
			printf("act ax = %.2fg, act ay = %.2fg, act az = %.2fg\r\n", accel_x_act, accel_y_act, accel_z_act);
			printf("act temp = %.2f°C\r\n", temp_act);
		} else {
			printf("Read data failed or returned non-zero!\r\n");
		}
		
		/* 延时 100ms 进行下一次获取 */
		usleep(100000); 
	}
	
	close(fd);	/* 关闭文件描述符 */	
	return 0;
}
