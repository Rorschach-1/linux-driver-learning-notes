/*
 * ╔═══════════════════════════════════════════════════════════════════════════╗
 * ║              用户空间测试程序 —— LED 驱动的测试 APP                       ║
 * ║                                                                         ║
 * ║  本文件是一个普通的用户空间程序，运行在开发板的 Linux 系统上。             ║
 * ║  它的作用是：通过 write() 系统调用向 /dev/led 写入 0 或 1，              ║
 * ║  从而控制 LED 灯的开关。                                                 ║
 * ║                                                                         ║
 * ║  使用方法（在开发板上执行）：                                              ║
 * ║    ./ledApp /dev/led 1    → 打开 LED（亮灯）                            ║
 * ║    ./ledApp /dev/led 0    → 关闭 LED（灭灯）                            ║
 * ║                                                                         ║
 * ║  编译方法（在 Ubuntu 虚拟机上交叉编译）：                                  ║
 * ║    arm-linux-gnueabihf-gcc ledApp.c -o ledApp                            ║
 * ╚═══════════════════════════════════════════════════════════════════════════╝
 *
 * ┌──────────────────────────────────────────────────────────────────────┐
 * │            完整数据流：从用户命令到 LED 亮灭                          │
 * ├──────────────────────────────────────────────────────────────────────┤
 * │                                                                    │
 * │  终端输入: ./ledApp /dev/led 1                                     │
 * │       │                                                            │
 * │       ▼                                                            │
 * │  main() 解析 argv[2]="1" → databuf[0]=1                           │
 * │       │                                                            │
 * │       ▼                                                            │
 * │  write(fd, databuf, 1)                  [用户空间]                  │
 * │       │                                                            │
 * │  ─ ─ ─ ─ ─ ─ 系统调用边界 ─ ─ ─ ─ ─ ─                             │
 * │       │                                                            │
 * │       ▼                                                            │
 * │  led_write() → copy_from_user()         [内核空间]                  │
 * │       │                                                            │
 * │       ▼                                                            │
 * │  led_switch(LEDON)                                                 │
 * │       │                                                            │
 * │       ▼                                                            │
 * │  readl(GPIO1_DR) → val &= ~(1<<3) → writel(val, GPIO1_DR)         │
 * │       │                                                            │
 * │       ▼                                                            │
 * │  GPIO1_IO03 引脚输出低电平 → LED 灯亮起！                           │
 * │                                                                    │
 * └──────────────────────────────────────────────────────────────────────┘
 */

/* =========================================================================
 *  头文件 —— 用户空间标准库
 * =========================================================================
 */
#include "stdio.h"      /* printf()                                          */
#include "unistd.h"      /* read(), write(), close()                         */
#include "sys/types.h"   /* 系统数据类型                                      */
#include "sys/stat.h"    /* 文件状态相关                                      */
#include "fcntl.h"       /* open(), O_RDWR                                   */
#include "stdlib.h"      /* atoi() —— 字符串转整数                            */
#include "string.h"      /* memcpy() 等字符串/内存操作                        */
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

#define LEDOFF 	0   /* 关灯命令，和驱动中的 LEDOFF 值一致 */
#define LEDON 	1   /* 开灯命令，和驱动中的 LEDON 值一致  */

/*
 * =========================================================================
 *  main 函数
 * =========================================================================
 *
 *  【对比 01_chrdevbase 的 App】
 *  01 的 App 有读和写两种操作（argv[2]=1 读，argv[2]=2 写）。
 *  本例的 App 只有写操作，因为 LED 只需要"控制"（写 1/0），不需要"读取"。
 *  而 argv[2] 的含义也变了：不再是"读/写选择"，而是直接就是命令值（0=关, 1=开）。
 */
int main(int argc, char *argv[])
{
	int fd, retvalue;
	char *filename;
	unsigned char databuf[1];   /* 1 字节的命令缓冲区 */
	
	/* ─── 参数检查 ─── */
	if(argc != 3){
		printf("Error Usage!\r\n");
		return -1;
	}

	filename = argv[1];     /* 设备文件路径，如 "/dev/led" */

	/* ─── 打开设备 ─── */
	/*
	 *  open() 会触发内核调用 led_open()
	 *  成功返回文件描述符 fd，失败返回负值
	 */
	fd = open(filename, O_RDWR);
	if(fd < 0){
		printf("file %s open failed!\r\n", argv[1]);
		return -1;
	}

	/* ─── 解析命令并发送给驱动 ─── */
	/*
	 *  atoi(argv[2]) 把命令行参数 "0" 或 "1" 转换为整数。
	 *  存入 databuf[0]，然后通过 write() 发送给驱动。
	 *
	 *  write(fd, databuf, sizeof(databuf)) 的参数：
	 *    fd：设备文件描述符
	 *    databuf：要发送的数据（1 字节：0 或 1）
	 *    sizeof(databuf)：数据长度 = 1 字节
	 *
	 *  内核收到后：
	 *    → led_write() 被调用
	 *    → copy_from_user 把这 1 字节拷贝到内核
	 *    → 根据值调用 led_switch(LEDON) 或 led_switch(LEDOFF)
	 *    → writel 操作 GPIO 寄存器控制 LED
	 */
	databuf[0] = atoi(argv[2]);	/* 要执行的操作：0=关灯, 1=开灯 */

	/* 向 /dev/led 文件写入数据（控制 LED） */
	retvalue = write(fd, databuf, sizeof(databuf));
	if(retvalue < 0){
		printf("LED Control Failed!\r\n");
		close(fd);
		return -1;
	}

	/* ─── 关闭设备 ─── */
	retvalue = close(fd);
	if(retvalue < 0){
		printf("file %s close failed!\r\n", argv[1]);
		return -1;
	}
	return 0;
}
