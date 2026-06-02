/*
 * ╔═══════════════════════════════════════════════════════════════════════════╗
 * ║             用户空间测试程序 —— 按键输入状态检测试应用                    ║
 * ║                                                                         ║
 * ║  本测试程序用于检测开发板上的 KEY0 按键。当用户按下按键并释放后，           ║
 * ║  应用层能够捕获对应的按键数值并打印到控制台。                             ║
 * ║                                                                         ║
 * ║  【读取机制分析：轮询查询】                                              ║
 * ║    - 程序在打开设备 `/dev/key` 后，会进入一个死循环 `while(1)`。          ║
 * ║    - 在循环内部，不断调用 read() 系统调用读取 4 字节的 keyvalue。          ║
 * ║    - 若按键未按下，read() 立即返回 `INVAKEY` (0x00)，循环继续狂奔。       ║
 * ║    - 若按键按下且未释放，内核驱动会卡死在 read()，直到按键释放后返回        ║
 * ║      `KEY0VALUE` (0xF0)。                                               ║
 * ║    - 程序检测到 `keyvalue == KEY0VALUE`，则在控制台打印按下提示。          ║
 * ║                                                                         ║
 * ║  使用方法：                                                             ║
 * ║    1. 启动程序: ./keyApp /dev/key                                       ║
 * ║    2. 按下开发板上的 KEY0，观察控制台的按键值输出。                       ║
 * ║                                                                         ║
 * ║  编译方法（在 Ubuntu 交叉编译）：                                         ║
 * ║    arm-linux-gnueabihf-gcc keyApp.c -o keyApp                            ║
 * ╚═══════════════════════════════════════════════════════════════════════════╝
 */

#include "stdio.h"      /* printf() */
#include "unistd.h"     /* read(), close() */
#include "sys/types.h"  /* 基本系统数据类型 */
#include "sys/stat.h"   /* 文件状态定义 */
#include "fcntl.h"      /* open(), O_RDWR */
#include "stdlib.h"     /* atoi() */
#include "string.h"     /* memset() 等 */

/***************************************************************
Copyright © ALIENTEK Co., Ltd. 1998-2029. All rights reserved.
文件名		: keyApp.c
作者	  	: 左忠凯
版本	   	: V1.0
描述	   	: 按键输入测试应用程序
其他	   	: 无
使用方法	 ：./keyApp /dev/key  
论坛 	   	: www.openedv.com
日志	   	: 初版V1.0 2019/1/30 左忠凯创建
***************************************************************/

/* 与驱动程序相配合的按键状态键值 */
#define KEY0VALUE	0XF0    /* 有效的按键按下键值 */
#define INVAKEY		0X00    /* 无效的未按下状态键值 */

/**
 * @description		: main主程序入口
 * @param - argc 	: 参数个数
 * @param - argv 	: 参数列表
 * @return 			: 0 成功; -1 失败
 */
int main(int argc, char *argv[])
{
	int fd, ret;
	char *filename;
	int keyvalue;
	
	/* 1、验证参数合法性 */
	if(argc != 2){
		printf("Error Usage!\r\n");
		printf("Usage: %s <dev_file>\r\n", argv[0]);
		return -1;
	}

	filename = argv[1]; /* 获取设备文件名 */

	/* 2、以可读写模式打开按键驱动文件 */
	/* open() 系统调用触发驱动中的 key_open()，在此期间会完成 GPIO 的初始化 */
	fd = open(filename, O_RDWR);
	if(fd < 0){
		printf("file %s open failed!\r\n", argv[1]);
		return -1;
	}

	/* 3、循环读取按键值数据 
	 * 这是一个无限循环。由于本驱动是非阻塞设计的（没按下时立即返回 INVAKEY），
	 * 所以如果没按按键，App 实际上在以极高的频率频繁执行 read 轮询，
	 * 会消耗不少用户空间的 CPU。
	 */
	while(1) {
		/* read() 系统调用会挂起或获取数据，触发驱动的 key_read() */
		read(fd, &keyvalue, sizeof(keyvalue));
		
		/* 判断返回的键值是否有效 (等于 KEY0VALUE 表示按键确实发生了一次按压释放) */
		if (keyvalue == KEY0VALUE) {	
			printf("KEY0 Press, value = %#X\r\n", keyvalue); /* 打印按键按下通知 */
		}
	}

	/* 4、关闭设备 (实际上由于上面是 while(1) 循环，这行代码在正常情况下不会执行到，
	 * 但这是规范的应用编写所必需的收尾步骤)
	 */
	ret = close(fd); 
	if(ret < 0){
		printf("file %s close failed!\r\n", argv[1]);
		return -1;
	}
	return 0;
}
