/*
 * ============================================================================
 * 【ledApp.c —— Platform 驱动测试应用程序】
 * ============================================================================
 *
 * 功能说明
 * ────────
 *   本应用程序配合 leddevice 寄存器模块和 leddriver 平台驱动使用，
 *   在用户空间通过向字符设备节点写入数据来控制 LED 灯的开和关。
 *
 * 使用方法
 * ────────
 *   1. 编译 App：
 *      arm-linux-gnueabihf-gcc ledApp.c -o ledApp
 *   2. 加载内核模块：
 *      depmod
 *      modprobe leddevice.ko  (加载设备描述模块)
 *      modprobe leddriver.ko  (加载驱动逻辑模块，此时两者匹配成功，打印 "led driver and device has matched!")
 *   3. 运行测试：
 *      点亮 LED：./ledApp /dev/platled 1
 *      熄灭 LED：./ledApp /dev/platled 0
 *   4. 卸载模块：
 *      rmmod leddriver
 *      rmmod leddevice
 *
 * ============================================================================
 */

#include "stdio.h"
#include "unistd.h"
#include "sys/types.h"
#include "sys/stat.h"
#include "fcntl.h"
#include "stdlib.h"
#include "string.h"

/***************************************************************
Copyright © ALIENTEK Co., Ltd. 1998-2029. All rights reserved.
文件名		: ledApp.c
作者	  	: 左忠凯
版本	   	: V1.0
描述	   	: platform驱动测试APP。
其他	   	: 无
使用方法	：./ledApp /dev/platled  0 关闭LED
		     ./ledApp /dev/platled  1 打开LED		
论坛 	   	: www.openedv.com
日志	   	: 初版V1.0 2019/8/16 左忠凯创建
***************************************************************/

#define LEDOFF 	0
#define LEDON 	1

/*
 * @description		: main主程序
 * @param - argc 	: argv数组元素个数
 * @param - argv 	: 具体参数
 * @return 			: 0 成功; 其他 失败
 */
int main(int argc, char *argv[])
{
	int fd, retvalue;
	char *filename;
	unsigned char databuf[2];	/* 传输缓冲，存放控制指令 */
	
	/* 检查参数个数是否正确 */
	if(argc != 3){
		printf("Error Usage!\r\n");
		printf("Usage: %s <dev_path> <0|1>\r\n", argv[0]);
		return -1;
	}

	filename = argv[1];

	/* 打开led驱动文件节点
	 * 打开模式为：O_RDWR 可读写模式
	 */
	fd = open(filename, O_RDWR);
	if(fd < 0){
		printf("file %s open failed!\r\n", argv[1]);
		return -1;
	}
	
	/* 🔑 获取要执行的操作：1 表示打开，0 表示关闭 
	 * atoi 将字符串转换为整型值，然后保存在 databuf[0] 中
	 */
	databuf[0] = atoi(argv[2]);	
	
	/* 🔑 向驱动写入控制数据
	 * 这里写入 2 个字节，驱动端会取首字节 databuf[0] 作为控制开关：
	 * · 1 (LEDON) -> 点亮 LED
	 * · 0 (LEDOFF) -> 熄灭 LED
	 */
	retvalue = write(fd, databuf, sizeof(databuf));
	if(retvalue < 0){
		printf("LED Control Failed!\r\n");
		close(fd);
		return -1;
	}

	/* 关闭文件描述符 */
	retvalue = close(fd); 
	if(retvalue < 0){
		printf("file %s close failed!\r\n", argv[1]);
		return -1;
	}
	return 0;
}
