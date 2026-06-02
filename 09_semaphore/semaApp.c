/*
 * ╔═══════════════════════════════════════════════════════════════════════════╗
 * ║             用户空间测试程序 —— 信号量互斥访问测试 APP                   ║
 * ║                                                                         ║
 * ║  本测试程序用于验证驱动中基于信号量的进程阻塞与唤醒机制。                  ║
 * ║                                                                         ║
 * ║  【测试原理：模拟长期独占与挂起睡眠】                                    ║
 * ║    - 程序成功打开设备文件 `/dev/gpioled` 后，向其写入 LED 状态命令。       ║
 * ║    - 写入完成后，程序将使用 sleep(5) 模拟长达 25 秒的独占期。               ║
 * ║    - 在这 25 秒期间，驱动中的信号量 `sem` 的计数值为 0。                  ║
 * ║    - 如果在此期间，用户在另一个终端运行本程序（即 App B），                ║
 * ║      App B 调用 open() 时，因为信号量为 0，App B 进程会**直接在 open()**  ║
 * ║      **系统调用处进入挂起（休眠）状态**，控制台不会输出任何出错信息。     ║
 * ║    - 直到 App A 运行结束（或者被 Ctrl+C 中断），调用 close() 释放信号量   ║
 * ║      （信号量加 1），App B 进程才会被内核自动唤醒，open() 返回成功，      ║
 * ║      接着执行 App B 自己的写入和 25 秒占用逻辑。                         ║
 * ║                                                                         ║
 * ║  使用方法与观察重点：                                                    ║
 * ║    1. 终端1 启动 App A: ./semaApp /dev/gpioled 1                          ║
 * ║    2. 终端2 启动 App B: ./semaApp /dev/gpioled 0                          ║
 * ║    3. 观察：终端2 此时会**卡住（阻塞休眠）**。                             ║
 * ║    4. 当 25 秒后 终端1 运行结束，终端2 会**瞬间被唤醒**并开始打印秒数。       ║
 * ║                                                                         ║
 * ║  编译方法（在 Ubuntu 交叉编译）：                                         ║
 * ║    arm-linux-gnueabihf-gcc semaApp.c -o semaApp                          ║
 * ╚═══════════════════════════════════════════════════════════════════════════╝
 */

#include "stdio.h"      /* printf() */
#include "unistd.h"     /* sleep(), write(), close() */
#include "sys/types.h"  /* 系统基本数据类型 */
#include "sys/stat.h"   /* 文件属性/状态定义 */
#include "fcntl.h"      /* open(), O_RDWR */
#include "stdlib.h"     /* atoi() */
#include "string.h"     /* memset() 等 */

/***************************************************************
Copyright © ALIENTEK Co., Ltd. 1998-2029. All rights reserved.
文件名		: semaApp.c
作者	  	: 左忠凯
版本	   	: V1.0
描述	   	: 信号量测试APP，测试信号量变量能不能实现一次
			 只允许一个应用程序使用LED。
其他	   	: 无
使用方法	 ：./semaApp /dev/gpioled  0 关闭LED灯
		     ./semaApp /dev/gpioled  1 打开LED灯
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
	
	/* 1、验证参数个数 */
	if(argc != 3){
		printf("Error Usage!\r\n");
		printf("Usage: %s <dev_file> <0|1>\r\n", argv[0]);
		return -1;
	}

	filename = argv[1]; /* 获取设备节点文件名 */

	/* 2、打开驱动设备文件 */
	/* 
	 * 【阻塞等待点】
	 * 如果设备已经被另一个 App 占用（信号量为 0）：
	 * 这里的 open() 调用会阻塞（挂起睡眠），直到信号量被释放或者被 Ctrl+C 中断信号打断。
	 */
	fd = open(filename, O_RDWR);
	if(fd < 0){
		/* 
		 * 如果是正常等待被释放后唤醒，open 最终会返回成功。
		 * 如果是调用被中断信号（如 Ctrl+C）打断，open 会返回失败并退出。
		 */
		printf("file %s open failed!\r\n", argv[1]);
		return -1;
	}

	/* 3、转换控制命令并写入设备 */
	databuf[0] = atoi(argv[2]);

	/* write() 系统调用操作硬件 LED */
	retvalue = write(fd, databuf, sizeof(databuf));
	if(retvalue < 0){
		printf("LED Control Failed!\r\n");
		close(fd); /* 写入失败时也必须正常关闭 fd 以释放信号量 */
		return -1;
	}

	/* 4、模拟设备占用 25 秒 
	 * 每 5 秒打印一次信息，循环 5 次。在此期间，本进程一直握有该信号量。
	 */
	while(1) {
		sleep(5);
		cnt++;
		printf("App running times:%d\r\n", cnt);
		if(cnt >= 5) break;
	}

	printf("App running finished!\r\n");

	/* 5、正常关闭设备文件描述符
	 * close() 会触发驱动的 led_release()，进而调用 up() 释放信号量，
	 * 此时在等待队列里挂起休眠的其它进程会被立即唤醒。
	 */
	retvalue = close(fd); 
	if(retvalue < 0){
		printf("file %s close failed!\r\n", argv[1]);
		return -1;
	}
	return 0;
}
