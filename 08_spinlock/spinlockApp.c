/*
 * ╔═══════════════════════════════════════════════════════════════════════════╗
 * ║             用户空间测试程序 —— 自旋锁互斥访问测试 APP                   ║
 * ║                                                                         ║
 * ║  本测试程序用于验证驱动中基于自旋锁的状态标志互斥保护是否正常工作。        ║
 * ║                                                                         ║
 * ║  【测试原理：模拟长期独占】                                              ║
 * ║    - 程序成功打开设备文件 `/dev/gpioled` 后，向其写入 LED 状态命令。       ║
 * ║    - 写入完成后，程序将使用 sleep(5) 模拟长达 25 秒的独占期。               ║
 * ║    - 在这 25 秒期间，本进程一直握有文件描述符，驱动层中的全局状态变量     ║
 * ║      `dev_stats` 保持为 1。                                             ║
 * ║    - 若在此独占期间，用户在另一个终端运行本程序（试图控制 LED），         ║
 * ║      新进程在调用 open() 时，驱动中的 `led_open` 会在自旋锁的保护下读取   ║
 * ║      到 `dev_stats = 1`，并向其返回忙碌错误 `-EBUSY`。                 ║
 * ║    - 从而新进程的 open() 将会报错失败，无法打断前一个进程的运行，         ║
 * ║      实现了对 LED 设备的互斥访问保护。                                  ║
 * ║                                                                         ║
 * ║  使用方法：                                                             ║
 * ║    终端1 (启动App A): ./spinlockApp /dev/gpioled 1                     ║
 * ║    终端2 (在此期间启动App B): ./spinlockApp /dev/gpioled 0                     ║
 * ║                                                                         ║
 * ║  编译方法（在 Ubuntu 交叉编译）：                                         ║
 * ║    arm-linux-gnueabihf-gcc spinlockApp.c -o spinlockApp                  ║
 * ╚═══════════════════════════════════════════════════════════════════════════╝
 */

#include "stdio.h"      /* printf() */
#include "unistd.h"     /* sleep(), write(), close() */
#include "sys/types.h"  /* 系统基本数据类型 */
#include "sys/stat.h"   /* 文件状态结构 */
#include "fcntl.h"      /* open(), O_RDWR */
#include "stdlib.h"     /* atoi() */
#include "string.h"     /* memset() 等 */

/***************************************************************
Copyright © ALIENTEK Co., Ltd. 1998-2029. All rights reserved.
文件名		: spinlockApp.c
作者	  	: 左忠凯
版本	   	: V1.0
描述	   	: 自选锁测试APP，测试自选锁变量能不能实现一次
			 只允许一个应用程序使用LED。
其他	   	: 无
使用方法	 ：./spinlockApp /dev/gpioled  0 关闭LED灯
		     ./spinlockApp /dev/gpioled  1 打开LED灯
论坛 	   	: www.openedv.com
日志	   	: 初版V1.0 2019/1/30 左忠凯创建
***************************************************************/

#define LEDOFF 	0       /* 灭灯命令 */
#define LEDON 	1       /* 亮灯命令 */

/**
 * @description		: main主程序
 * @param - argc 	: 参数个数
 * @param - argv 	: 参数列表
 * @return 			: 0 成功; -1 失败
 */
int main(int argc, char *argv[])
{
	int fd, retvalue;
	char *filename;
	unsigned char cnt = 0;
	unsigned char databuf[1];
	
	/* 1、验证命令行参数合法性 */
	if(argc != 3){
		printf("Error Usage!\r\n");
		printf("Usage: %s <dev_file> <0|1>\r\n", argv[0]);
		return -1;
	}

	filename = argv[1]; /* 获取设备文件名 */

	/* 2、以可读写模式打开字符设备 */
	/* 
	 * 【独占测试点】
	 * 如果前一个 App 处于 25 秒独占阶段，本 open() 系统调用会失败，返回 -1。
	 */
	fd = open(filename, O_RDWR);
	if(fd < 0){
		printf("file %s open failed! (Maybe occupied by another process)\r\n", argv[1]);
		return -1;
	}

	/* 3、提取并写入 LED 状态命令 */
	databuf[0] = atoi(argv[2]);	/* 将开关控制命令转换成整数写入缓冲区 */

	/* 写入控制命令到驱动，控制 LED 灯的物理状态 */
	retvalue = write(fd, databuf, sizeof(databuf));
	if(retvalue < 0){
		printf("LED Control Failed!\r\n");
		close(fd); /* 失败时及时关闭 fd，清理内核中 dev_stats 标志 */
		return -1;
	}

	/* 4、模拟设备占用 25 秒
	 * 每 5 秒打印一次信息，循环 5 次。在此期间驱动中的 `dev_stats` 保持为 1。
	 */
	while(1) {
		sleep(5);
		cnt++;
		printf("App running times:%d\r\n", cnt);
		if(cnt >= 5) break;
	}

	printf("App running finished!\r\n");

	/* 5、正常关闭设备文件描述符
	 * close() 会触发驱动的 led_release()，在自旋锁保护下将 `dev_stats` 自减回 0。
	 * 释放 LED 占用权，允许其他进程成功打开并操作设备。
	 */
	retvalue = close(fd); 
	if(retvalue < 0){
		printf("file %s close failed!\r\n", argv[1]);
		return -1;
	}
	return 0;
}
