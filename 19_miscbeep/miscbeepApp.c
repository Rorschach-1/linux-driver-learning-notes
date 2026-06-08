/*
 * ============================================================================
 * 【miscbeepApp.c —— MISC 杂项设备测试应用程序】
 * ============================================================================
 *
 * 功能说明
 * ────────
 *   本应用配合 miscbeep 平台杂项驱动使用，从用户空间对 `/dev/miscbeep` 进行写入，
 *   实现对开发板蜂鸣器（BEEP）状态的开启与关闭。
 *
 * 使用方法
 * ────────
 *   1. 编译 App：
 *      arm-linux-gnueabihf-gcc miscbeepApp.c -o miscbeepApp
 *   2. 加载内核模块：
 *      depmod
 *      modprobe miscbeep.ko (加载杂项设备驱动模块，成功加载后将自动创建设备节点)
 *   3. 运行测试：
 *      开启蜂鸣器：./miscbeepApp /dev/miscbeep 1
 *      关闭蜂鸣器：./miscbeepApp /dev/miscbeep 0
 *   4. 卸载模块：
 *      rmmod miscbeep.ko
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
文件名		: miscbeepApp.c
作者	  	: 左忠凯
版本	   	: V1.0
描述	   	: MISC驱动框架下的 beep 测试 APP。
其他	   	: 无
使用方法	：./miscbeepApp /dev/miscbeep 0 关闭蜂鸣器
		     ./miscbeepApp /dev/miscbeep 1 打开蜂鸣器
论坛 	   	: www.openedv.com
日志	   	: 初版V1.0 2019/8/20 左忠凯创建
***************************************************************/

#define BEEPOFF	0
#define BEEPON 	1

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
	unsigned char databuf[1];	/* 传输缓冲区 */
	
	/* 校验命令行参数个数 */
	if(argc != 3){
		printf("Error Usage!\r\n");
		printf("Usage: %s <dev_path> <0|1>\r\n", argv[0]);
		return -1;
	}

	filename = argv[1];
	
	/* 打开指定的杂项设备节点 (通常为 /dev/miscbeep) */
	fd = open(filename, O_RDWR);	
	if(fd < 0){
		printf("file %s open failed!\r\n", argv[1]);
		return -1;
	}

	/* 🔑 获取要执行的操作：1 为开，0 为关 */
	databuf[0] = atoi(argv[2]);	
	
	/* 🔑 写入数据至驱动，触发控制 */
	retvalue = write(fd, databuf, sizeof(databuf));
	if(retvalue < 0){
		printf("BEEP Control Failed!\r\n");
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
