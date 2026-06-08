/*
 * ============================================================================
 * 【ledApp.c —— 设备树 Platform 驱动测试应用程序】
 * ============================================================================
 *
 * 功能说明
 * ────────
 *   本应用程序配合基于设备树的 platform 驱动使用，通过向字符设备节点写入数据
 *   来控制开发板上的 LED0 状态（开或关）。
 *
 * 使用方法
 * ────────
 *   1. 编译 App：
 *      arm-linux-gnueabihf-gcc ledApp.c -o ledApp
 *   2. 加载内核模块：
 *      depmod
 *      modprobe leddriver.ko  (加载设备树 platform 驱动模块，如果设备树里已有对应节点，则立即匹配成功并执行 probe)
 *   3. 运行测试：
 *      点亮 LED：./ledApp /dev/dtsplatled 1
 *      熄灭 LED：./ledApp /dev/dtsplatled 0
 *   4. 卸载模块：
 *      rmmod leddriver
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
描述	   	: 设备树 platform 驱动测试应用程序。
其他	   	: 无
使用方法	：./ledApp /dev/dtsplatled 0 关闭LED
		     ./ledApp /dev/dtsplatled 1 打开LED		
论坛 	   	: www.openedv.com
日志	   	: 初版V1.0 2019/8/16 左忠凯创建
***************************************************************/

#define LEDOFF 	0
#define LEDON 	1

/*
 * @description		: main主程序
 * @param - argc 	: argv数组元素个数
 * @param - argv 	: 具体参数列表
 * @return 			: 0 成功; 其他 失败
 */
int main(int argc, char *argv[])
{
	int fd, retvalue;
	char *filename;
	unsigned char databuf[2];	/* 数据缓冲区 */
	
	/* 检查命令行参数个数 */
	if(argc != 3){
		printf("Error Usage!\r\n");
		printf("Usage: %s <dev_path> <0|1>\r\n", argv[0]);
		return -1;
	}

	filename = argv[1];

	/* 打开设备节点文件 (如 /dev/dtsplatled) */
	fd = open(filename, O_RDWR);
	if(fd < 0){
		printf("file %s open failed!\r\n", argv[1]);
		return -1;
	}
	
	/* 获取控制指令：0 表示关灯，1 表示开灯 */
	databuf[0] = atoi(argv[2]);	
	
	/* 写入控制命令到内核 */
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
