/*
 * ╔═══════════════════════════════════════════════════════════════════════════╗
 * ║             用户空间测试程序 —— 内核定时器及 ioctl 控制 APP              ║
 * ║                                                                         ║
 * ║  本测试程序用于通过系统调用 `ioctl()` 来控制驱动中的软件定时器。          ║
 * ║  用户在终端输入不同命令，可以实现开启定时器（LED闪烁）、关闭定时器        ║
 * ║  （LED常亮/常灭）以及修改闪烁周期的功能。                                ║
 * ║                                                                         ║
 * ║  【ioctl 控制交互机制】                                                 ║
 * ║    - 用户启动程序后，会看到 "Input CMD:" 的提示。                         ║
 * ║    - 输入 1：关闭 LED 定时器（通过 ioctl 发送 CLOSE_CMD）。              ║
 * ║    - 输入 2：打开 LED 定时器（通过 ioctl 发送 OPEN_CMD）。               ║
 * ║    - 输入 3：修改闪烁周期。程序会进一步提示 "Input Timer Period:"，         ║
 * ║      用户输入新的周期值（单位为毫秒，如 200 代表 200ms），随后程序调用    ║
 * ║      ioctl(fd, SETPERIOD_CMD, arg) 将新周期下发到驱动。                   ║
 * ║                                                                         ║
 * ║  使用方法：                                                             ║
 * ║    1. 启动 App: ./timerApp /dev/timer                                   ║
 * ║    2. 根据命令行交互，输入 2 开启闪烁，输入 3 后再输入 200 修改为高速闪烁。  ║
 * ║                                                                         ║
 * ║  编译方法（在 Ubuntu 交叉编译）：                                         ║
 * ║    arm-linux-gnueabihf-gcc timerApp.c -o timerApp                        ║
 * ╚═══════════════════════════════════════════════════════════════════════════╝
 */

#include "stdio.h"      /* printf(), scanf() */
#include "unistd.h"     /* close() */
#include "sys/types.h"  /* 系统基本数据类型 */
#include "sys/stat.h"   /* 文件状态定义 */
#include "fcntl.h"      /* open(), O_RDWR */
#include "stdlib.h"     /* atoi() */
#include "string.h"     /* memset() 等 */
#include "linux/ioctl.h"/* 包含内核 ioctl 指令定义相关的宏库 */

/***************************************************************
Copyright © ALIENTEK Co., Ltd. 1998-2029. All rights reserved.
文件名		: timerApp.c
作者	  	: 左忠凯
版本	   	: V1.0
描述	   	: 定时器测试应用程序
其他	   	: 无
使用方法	：./timertest /dev/timer 打开测试App
论坛 	   	: www.openedv.com
日志	   	: 初版V1.0 2019/7/24 左忠凯创建
***************************************************************/

/* 
 * 【与驱动完全匹配的 ioctl 命令号定义】
 * 魔数 0XEF 必须与驱动相同，序号必须一一对应，否则内核无法识别。
 */
#define CLOSE_CMD 		(_IO(0XEF, 0x1))	/* 关闭定时器命令 */
#define OPEN_CMD		(_IO(0XEF, 0x2))	/* 打开定时器命令 */
#define SETPERIOD_CMD	(_IO(0XEF, 0x3))	/* 设置定时器周期命令 */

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
	unsigned int cmd;
	unsigned int arg;
	unsigned char str[100]; /* 临时缓冲区，用于清理输入流中的脏字符 */

	/* 1、验证参数个数 */
	if (argc != 2) {
		printf("Error Usage!\r\n");
		printf("Usage: %s <dev_file>\r\n", argv[0]);
		return -1;
	}

	filename = argv[1]; /* 获取设备文件名，如 "/dev/timer" */

	/* 2、以可读写方式打开字符设备 */
	fd = open(filename, O_RDWR);
	if (fd < 0) {
		printf("Can't open file %s\r\n", filename);
		return -1;
	}

	/* 3、进入控制交互死循环 */
	while (1) {
		printf("Input CMD (1:Close, 2:Open, 3:SetPeriod): ");
		ret = scanf("%d", &cmd); /* 阻塞等待用户输入命令数字 */
		if (ret != 1) {				/* 若输入非数字字符导致 scanf 匹配失败 */
			gets(str);				/* 使用 gets 清空输入缓冲区，防止程序无限死循环报错 */
			continue;
		}

		/* 根据输入值映射到内核识别的 ioctl 命令字 */
		if(cmd == 1) {
			cmd = CLOSE_CMD;
		} else if(cmd == 2) {
			cmd = OPEN_CMD;
		} else if(cmd == 3) {
			cmd = SETPERIOD_CMD;	/* 设置周期值命令 */
			printf("Input Timer Period (ms): ");
			ret = scanf("%d", &arg); /* 获取新周期数值参数 */
			if (ret != 1) {			/* 参数输入错误处理 */
				gets(str);			/* 清理缓冲区 */
				continue;
			}
		} else {
			printf("Invalid Command!\r\n");
			continue;
		}
		
		/* 
		 * 4、使用 ioctl 系统调用下发指令到驱动 
		 * 最终会触发驱动中绑定的 `timer_unlocked_ioctl` 函数的执行。
		 */
		ioctl(fd, cmd, arg);		
	}

	/* 5、关闭设备描述符 (虽然有上面的 while(1)，但这仍是良好编程规范) */
	close(fd);
	return 0;
}
