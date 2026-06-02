/*
 * ╔═══════════════════════════════════════════════════════════════════════════╗
 * ║             用户空间测试程序 —— 原子变量互斥访问测试 APP                 ║
 * ║                                                                         ║
 * ║  本测试程序用于验证驱动中的原子变量互斥锁是否生效。                        ║
 * ║                                                                         ║
 * ║  【测试原理：模拟长期独占】                                              ║
 * ║    - 程序在成功打开设备后，会执行写入操作，然后进入一个长达 25 秒的       ║
 * ║      while 循环（使用 sleep(5) 循环 5 次）。                              ║
 * ║    - 在这 25 秒的设备独占期间，驱动中的原子锁 `lock` 保持为 0。          ║
 * ║    - 如果用户在此期间在另一个终端同时运行本程序（即 App B），             ║
 * ║      由于 lock 为 0，App B 调用 open() 时驱动会返回 -EBUSY，从而导致     ║
 * ║      App B 的 open() 失败，输出 "open failed!" 并退出。                   ║
 * ║                                                                         ║
 * ║  使用方法：                                                             ║
 * ║    终端1 (启动App A): ./atomicApp /dev/gpioled 1                       ║
 * ║    终端2 (在此期间启动App B): ./atomicApp /dev/gpioled 0                     ║
 * ║                                                                         ║
 * ║  编译方法（在 Ubuntu 交叉编译）：                                         ║
 * ║    arm-linux-gnueabihf-gcc atomicApp.c -o atomicApp                      ║
 * ╚═══════════════════════════════════════════════════════════════════════════╝
 */

#include "stdio.h"      /* printf() */
#include "unistd.h"     /* sleep(), write(), close() */
#include "sys/types.h"  /* 系统类型定义 */
#include "sys/stat.h"   /* 文件状态定义 */
#include "fcntl.h"      /* open(), O_RDWR */
#include "stdlib.h"     /* atoi() */
#include "string.h"     /* memset() 等 */

/***************************************************************
Copyright © ALIENTEK Co., Ltd. 1998-2029. All rights reserved.
文件名		: atomicApp.c
作者	  	: 左忠凯
版本	   	: V1.0
描述	   	: 原子变量测试APP，测试原子变量能不能实现一次
			 只允许一个应用程序使用LED。
其他	   	: 无
使用方法	 ：./atomicApp /dev/gpioled  0 关闭LED灯
		     ./atomicApp /dev/gpioled  1 打开LED灯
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
	
	/* 1、校验命令行参数是否完整 */
	if(argc != 3){
		printf("Error Usage!\r\n");
		printf("Usage: %s <dev_file> <0|1>\r\n", argv[0]);
		return -1;
	}

	filename = argv[1]; /* 获取设备文件名，如 "/dev/gpioled" */

	/* 2、打开驱动设备文件 */
	/* 
	 * 【互斥校验点】
	 * open() 触发驱动的 led_open()：
	 * - 如果是第一个运行的进程，将成功打开，返回文件描述符 fd。
	 * - 如果是第二个运行的进程（在 25 秒独占期内），内核驱动会返回 -EBUSY，
	 *   在用户空间 open 会返回 -1，并向 errno 写入错误标志。
	 */
	fd = open(filename, O_RDWR);
	if(fd < 0){
		printf("file %s open failed! (Maybe occupied by another process)\r\n", argv[1]);
		return -1;
	}

	/* 3、转换开关命令并写入驱动 */
	databuf[0] = atoi(argv[2]);	/* 将 "0" 或 "1" 转换成 0 或 1 */

	/* write() 系统调用会触发驱动的 led_write() 并对 LED 硬件进行操作 */
	retvalue = write(fd, databuf, sizeof(databuf));
	if(retvalue < 0){
		printf("LED Control Failed!\r\n");
		close(fd); /* 控制失败也需要及时关闭 fd 以防泄漏句柄及锁资源 */
		return -1;
	}

	/* 4、模拟设备占用 25 秒 
	 * 每 5 秒打印一次运行次数，循环 5 次，总计 25 秒。
	 * 在此期间，当前进程一直占用该设备文件句柄，内核驱动的 atomic 锁处于被锁状态。
	 */
	while(1) {
		sleep(5);
		cnt++;
		printf("App running times:%d\r\n", cnt);
		if(cnt >= 5) break;
	}

	printf("App running finished!\r\n");

	/* 5、关闭文件描述符
	 * close() 系统调用会触发驱动的 led_release()。
	 * 驱动的 release 回调中会自增原子锁（lock = 1），从而释放 LED 设备，
	 * 允许下一个应用对其进行打开操作。
	 */
	retvalue = close(fd); 
	if(retvalue < 0){
		printf("file %s close failed!\r\n", argv[1]);
		return -1;
	}
	return 0;
}
