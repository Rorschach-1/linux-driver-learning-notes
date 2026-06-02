/*
 * ╔═══════════════════════════════════════════════════════════════════════════╗
 * ║              用户空间测试程序 —— 新字符设备 LED 测试 APP                  ║
 * ║                                                                         ║
 * ║  本文件是一个运行在开发板 Linux 用户空间的应用测试程序。                   ║
 * ║  它的作用是：打开指定的 LED 设备节点，从命令行获取开关状态命令，          ║
 * ║  使用标准 write() 系统调用将命令写入设备，从而控制开发板 LED 的亮灭。      ║
 * ║                                                                         ║
 * ║  【自动创建节点带来的使用便利】                                         ║
 * ║    在 02_led 驱动中，由于没有自动创建设备节点，上层应用运行时需要先：      ║
 * ║      mknod /dev/led c 200 0                                             ║
 * ║    在本例 03_newchrled 中，insmod 加载模块后，系统已经自动生成了          ║
 * ║    设备文件 `/dev/newchrled`。用户可直接执行：                             ║
 * ║      ./ledApp /dev/newchrled 1   → 打开 LED (亮灯)                      ║
 * ║      ./ledApp /dev/newchrled 0   → 关闭 LED (灭灯)                      ║
 * ║                                                                         ║
 * ║  编译方法（在 Ubuntu 主机上交叉编译）：                                    ║
 * ║    arm-linux-gnueabihf-gcc ledApp.c -o ledApp                            ║
 * ╚═══════════════════════════════════════════════════════════════════════════╝
 *
 * ┌──────────────────────────────────────────────────────────────────────┐
 * │            用户空间到内核空间的数据流向 (以点亮 LED 为例)              │
 * ├──────────────────────────────────────────────────────────────────────┤
 * │                                                                    │
 * │  [用户终端] 输入命令: ./ledApp /dev/newchrled 1                    │
 * │       │                                                            │
 * │       ▼                                                            │
 * │  [ledApp/用户空间]                                                  │
 * │    1. open("/dev/newchrled", O_RDWR) 获取文件描述符 fd             │
 * │    2. atoi("1") 转换命令得到数据 databuf[0] = 1                     │
 * │    3. write(fd, databuf, 1) 发起系统调用                           │
 * │       │                                                            │
 * │  =========== 软中断(SWI) / 系统调用边界 ==========================   │
 * │       │                                                            │
 * │       ▼                                                            │
 * │  [VFS虚拟文件系统] 寻找到 /dev/newchrled 绑定的主次设备号，         │
 * │  定位到内核驱动 newchrled 中的 file_operations 结构体              │
 * │       │                                                            │
 * │       ▼                                                            │
 * │  [驱动程序/内核空间]                                                │
 * │    1. 调用 led_write() 函数                                         │
 * │    2. copy_from_user() 安全地将 databuf[0]=1 拷贝进内核临时变量     │
 * │    3. 调用 led_switch(LEDON)                                        │
 * │    4. writel() 将控制引脚 GPIO1_IO03 拉低                            │
 * │       │                                                            │
 * │       ▼                                                            │
 * │  [物理硬件] GPIO1_IO03 输出 0V 低电平 → LED 导通亮起               │
 * │                                                                    │
 * └──────────────────────────────────────────────────────────────────────┘
 */

#include "stdio.h"      /* 标准输入输出库: printf() */
#include "unistd.h"     /* Unix 标准系统调用接口: open(), write(), close() */
#include "sys/types.h"  /* 系统基本数据类型定义 */
#include "sys/stat.h"   /* 文件属性/状态结构体定义 */
#include "fcntl.h"      /* 文件控制定义: O_RDWR, O_RDONLY 等 */
#include "stdlib.h"     /* 标准库函数: atoi() */
#include "string.h"     /* 字符串及内存操作函数: memset() 等 */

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

#define LEDOFF 	0       /* 关灯命令字 (与驱动程序中的 LEDOFF 值保持一致) */
#define LEDON 	1       /* 开灯命令字 (与驱动程序中的 LEDON 值保持一致)  */

/**
 * @description		: main主程序入口
 * @param - argc 	: 命令行参数个数 (要求必须为 3，即：程序名 设备文件名 命令)
 * @param - argv 	: 参数字符串数组指针
 * @return 			: 0 运行成功; -1 运行失败
 */
int main(int argc, char *argv[])
{
	int fd, retvalue;
	char *filename;
	unsigned char databuf[1]; /* 存放要写入字符设备单字节命令缓冲区 */
	
	/* 1、校验入参个数是否合法 */
	if(argc != 3){
		printf("Error Usage!\r\n");
		printf("Usage: %s <dev_file> <0|1>\r\n", argv[0]);
		return -1;
	}

	/* 2、获取设备文件名 */
	filename = argv[1];

	/* 3、以可读写模式打开指定的字符设备 */
	/* 
	 * open() 系统调用会触发内核空间的 vfs_open() 
	 * 并最终调用到驱动中的 led_open()
	 */
	fd = open(filename, O_RDWR);
	if(fd < 0){
		printf("file %s open failed!\r\n", argv[1]);
		return -1;
	}

	/* 4、转换控制命令字 */
	/*
	 * 从 argv[2] 获取用户传入的开关状态 ("0" 或 "1")
	 * 使用 atoi() 将字符串转换为整型数值，然后存入缓冲区
	 */
	databuf[0] = atoi(argv[2]);

	/* 5、向字符设备中写入状态数据 */
	/*
	 * write() 系统调用会触发内核中驱动的 led_write()，
	 * 并通过 copy_from_user 把 databuf 的数据传入内核
	 */
	retvalue = write(fd, databuf, sizeof(databuf));
	if(retvalue < 0){
		printf("LED Control Failed!\r\n");
		close(fd); /* 写入失败时，必须先关闭文件描述符以释放句柄资源 */
		return -1;
	}

	/* 6、正常关闭文件描述符 */
	retvalue = close(fd);
	if(retvalue < 0){
		printf("file %s close failed!\r\n", argv[1]);
		return -1;
	}
	return 0;
}
