/*
 * ===========================================================================
 *                          头文件包含区域
 * ===========================================================================
 *
 * 本文件是用户空间应用程序，运行在 Linux 用户态，使用标准 C 库和 POSIX API。
 * 注意：这些头文件与内核驱动中的头文件完全不同。
 *   - 内核驱动使用 <linux/xxx.h>（内核头文件）
 *   - 用户程序使用 <stdio.h> 等（C 标准库/POSIX 头文件）
 */
#include "stdio.h"          /* printf() 标准输出函数                           */
#include "unistd.h"         /* close() 等 POSIX 文件操作函数                   */
#include "sys/types.h"      /* 基本系统数据类型 (pid_t, size_t, ssize_t 等)     */
#include "sys/stat.h"       /* 文件状态相关定义 (stat, chmod 等)                */
#include "fcntl.h"          /* open() 函数及文件控制选项 (O_RDWR 等)            */
#include "stdlib.h"         /* atoi() 字符串转整数函数                          */
#include "string.h"         /* 字符串操作函数 (memcpy, strlen 等，本文件未使用)   */
/***************************************************************
Copyright © ALIENTEK Co., Ltd. 1998-2029. All rights reserved.
文件名		: ledApp.c
作者	  	: 左忠凯
版本	   	: V1.0
描述	   	: chrdevbase驱测试APP。
其他	   	: 无
使用方法	 ：./ledtest /dev/led  0 关闭LED
		     ./ledtest /dev/led  1 打开LED		
论坛 	   	: www.openedv.com
日志	   	: 初版V1.0 2019/1/30 左忠凯创建
***************************************************************/

/* LED 状态宏定义，与内核驱动中的定义保持一致 */
#define LEDOFF 	0           /* 关灯：向驱动写入 0 */
#define LEDON 	1           /* 开灯：向驱动写入 1 */

/*
 * @description		: main主程序
 * @param - argc 	: argv数组元素个数
 * @param - argv 	: 具体参数
 *                    argv[0] = 程序名称 (如 "./ledApp")
 *                    argv[1] = 设备文件路径 (如 "/dev/gpioled")
 *                    argv[2] = LED 控制命令 ("0" = 关, "1" = 开)
 * @return 			: 0 成功;其他 失败
 *
 * 【工作流程】
 * 1. 检查命令行参数个数是否正确（必须为 3 个）
 * 2. 使用 open() 系统调用打开设备文件 → 触发内核驱动的 led_open()
 * 3. 使用 write() 系统调用写入控制数据 → 触发内核驱动的 led_write()
 * 4. 使用 close() 系统调用关闭设备文件 → 触发内核驱动的 led_release()
 *
 * 【用户空间与内核空间的数据传递】
 *                    用户空间                        内核空间
 *              ┌──────────────────┐            ┌──────────────────┐
 *              │ write(fd, buf, 1)│ ─────────→ │ copy_from_user() │
 *              │   buf[0] = 1     │            │ gpio_set_value() │
 *              └──────────────────┘            └──────────────────┘
 *
 * 用户程序调用 write() 后，数据通过内核的 copy_from_user() 拷贝到内核空间，
 * 然后驱动根据数据内容调用 gpio_set_value() 控制 LED 硬件。
 */
int main(int argc, char *argv[])
{
	int fd, retvalue;
	char *filename;
	unsigned char databuf[1];       /* 存放要发送给驱动的控制命令（1 字节） */
	
	/* =====================================================================
	 * 步骤 1：参数检查
	 * =====================================================================
	 * 必须传入 3 个参数：程序名、设备路径、控制命令
	 * 正确用法示例：
	 *   ./ledApp /dev/gpioled 1    （打开 LED）
	 *   ./ledApp /dev/gpioled 0    （关闭 LED）
	 */
	if(argc != 3){
		printf("Error Usage!\r\n");
		return -1;
	}

	filename = argv[1];     /* 获取设备文件路径，如 "/dev/gpioled" */

	/* =====================================================================
	 * 步骤 2：打开设备文件
	 * =====================================================================
	 * open() 系统调用会经过 VFS（虚拟文件系统）层，最终调用到内核驱动
	 * 中注册的 led_open() 函数。
	 * O_RDWR 表示以可读可写方式打开。
	 * 成功返回文件描述符（非负整数），失败返回 -1。
	 */
	fd = open(filename, O_RDWR);
	if(fd < 0){
		printf("file %s open failed!\r\n", argv[1]);
		return -1;
	}

	/* =====================================================================
	 * 步骤 3：发送控制命令
	 * =====================================================================
	 * atoi() 将命令行字符串参数 ("0" 或 "1") 转换为整数。
	 * 然后通过 write() 系统调用将 1 字节数据写入设备文件，
	 * 这会触发内核驱动中的 led_write() 函数，进而控制 GPIO 输出电平。
	 */
	databuf[0] = atoi(argv[2]);	/* 要执行的操作：打开(1)或关闭(0) */

	/* 向 /dev/gpioled 设备文件写入 1 字节数据 */
	retvalue = write(fd, databuf, sizeof(databuf));
	if(retvalue < 0){
		printf("LED Control Failed!\r\n");
		close(fd);
		return -1;
	}

	/* =====================================================================
	 * 步骤 4：关闭设备文件
	 * =====================================================================
	 * close() 系统调用会触发内核驱动中的 led_release() 函数。
	 * 良好的编程习惯：使用完设备后必须关闭，释放文件描述符。
	 */
	retvalue = close(fd); /* 关闭文件 */
	if(retvalue < 0){
		printf("file %s close failed!\r\n", argv[1]);
		return -1;
	}
	return 0;
}
