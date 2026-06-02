/*
 * ╔═══════════════════════════════════════════════════════════════════════════╗
 * ║             用户空间测试程序 —— 中断按键消抖测试应用                       ║
 * ║                                                                         ║
 * ║  本测试程序用于检测硬件中断及定时器消抖的按键数据上报。                     ║
 * ║                                                                         ║
 * ║  【用户层轮询读取机制（当前的妥协设计）】                                 ║
 * ║    - 由于驱动中目前没有加入“等待队列”（即没有实现阻塞式读），              ║
 * ║      若当前没有按键释放，驱动的 `read` 会直接向用户空间返回 `-EINVAL`。   ║
 * ║    - 为了捕获按键状态，本 App 使用了 `while(1)` 死循环，在循环内部不断     ║
 * ║      调用 `read(fd, &data, 1)`。                                        ║
 * ║    - 如果 read() 返回错误值（即返回值小于 0），App 会跳过，继续轮询。       ║
 * ║    - 如果读取成功且 data 包含有效的键值，则立刻在控制台打印按键信息。      ║
 * ║                                                                         ║
 * ║  使用方法：                                                             ║
 * ║    1. 启动 App: ./imx6uirqApp /dev/imx6uirq                             ║
 * ║    2. 按下并松开开发板上的 KEY0，观察控制台是否立刻输出按键的键值。        ║
 * ║                                                                         ║
 * ║  编译方法（在 Ubuntu 交叉编译）：                                         ║
 * ║    arm-linux-gnueabihf-gcc imx6uirqApp.c -o imx6uirqApp                  ║
 * ╚═══════════════════════════════════════════════════════════════════════════╝
 */

#include "stdio.h"      /* printf() */
#include "unistd.h"     /* read(), close() */
#include "sys/types.h"  /* 基本系统类型 */
#include "sys/stat.h"   /* 文件属性/状态 */
#include "fcntl.h"      /* open(), O_RDWR */
#include "stdlib.h"     /* atoi() */
#include "string.h"     /* memset() 等 */
#include "linux/ioctl.h"/* ioctl */

/***************************************************************
Copyright © ALIENTEK Co., Ltd. 1998-2029. All rights reserved.
文件名		: imx6uirqApp.c
作者	  	: 左忠凯
版本	   	: V1.0
描述	   	: 定时器测试应用程序
其他	   	: 无
使用方法	：./imx6uirqApp /dev/imx6uirq 打开测试App
论坛 	   	: www.openedv.com
日志	   	: 初版V1.0 2019/7/26 左忠凯创建
***************************************************************/

/**
 * @description		: main主程序入口
 * @param - argc 	: 参数个数
 * @param - argv 	: 参数列表
 * @return 			: 0 成功; 其他 失败
 */
int main(int argc, char *argv[])
{
	int fd;
	int ret = 0;
	char *filename;
	unsigned char data;
	
	/* 1、验证命令行参数 */
	if (argc != 2) {
		printf("Error Usage!\r\n");
		printf("Usage: %s <dev_file>\r\n", argv[0]);
		return -1;
	}

	filename = argv[1]; /* 获取设备文件名，如 "/dev/imx6uirq" */
	
	/* 2、以可读写模式打开中断按键设备 */
	fd = open(filename, O_RDWR);
	if (fd < 0) {
		printf("Can't open file %s\r\n", filename);
		return -1;
	}

	/* 3、死循环轮询读取按键状态
	 * 注意：当用户没有按下并松开按键时，read() 不会阻塞睡眠，而是瞬间返回失败（ret < 0）。
	 * 因此 App 会以占满 CPU 的频率重复 read()。
	 * 这在实际嵌入式产品中是不可容忍的（会导致设备发热、卡顿），
	 * 后续我们将用阻塞 IO（等待队列）将其优化为“无按键时进程自动休眠，按键松开时自动唤醒”。
	 */
	while (1) {
		ret = read(fd, &data, sizeof(data)); /* 调用系统 read */
		if (ret < 0) {  
			/* 数据读取错误或者无有效按键事件（读到 -EINVAL） */
			/* 在此保持沉默，不作任何打印，继续下一次循环 */
		} else {		
			/* 数据读取正确（表示成功捕获到了一个有效释放键值） */
			if (data) {
				printf("key value = %#X\r\n", data); /* 打印键值，KEY0 应为 0x01 */
			}
		}
	}
	
	/* 4、关闭设备描述符 */
	close(fd);
	return ret;
}
