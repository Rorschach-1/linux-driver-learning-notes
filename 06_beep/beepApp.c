/*
 * ===========================================================================
 *                        头文件包含区域
 * ===========================================================================
 *
 * 这些都是标准 C 库 / POSIX 系统调用头文件，用于用户空间应用程序。
 * 与内核驱动使用 <linux/xxx.h> 不同，应用程序使用标准库函数来与驱动交互。
 */
#include "fcntl.h"     /* open() 系统调用及文件访问模式 (O_RDWR等)      */
#include "stdio.h"     /* printf() 等标准输入输出函数                  */
#include "stdlib.h"    /* atoi() 字符串转整数                         */
#include "string.h"    /* 字符串操作函数                               */
#include "sys/stat.h"  /* 文件状态相关定义                             */
#include "sys/types.h" /* 系统数据类型定义 (pid_t, size_t 等)           */
#include "unistd.h"    /* close() 等 POSIX 系统调用                   */
/***************************************************************
Copyright © ALIENTEK Co., Ltd. 1998-2029. All rights reserved.
文件名		: beepApp.c
作者	  	: 左忠凯
版本	   	: V1.0
描述	   	: beep测试APP。
其他	   	: 无
使用方法	 ：./beepApp /dev/beep  0 关闭蜂鸣器
                     ./beepApp /dev/beep  1 打开蜂鸣器
论坛 	   	: www.openedv.com
日志	   	: 初版V1.0 2019/1/30 左忠凯创建
***************************************************************/

/* ===========================================================================
 *                          宏定义
 * ===========================================================================
 */
#define BEEPOFF 0 /* 关闭蜂鸣器的命令值 */
#define BEEPON 1  /* 打开蜂鸣器的命令值 */

/*
 * @description		: main主程序
 * @param - argc 	: argv数组元素个数
 * @param - argv 	: 具体参数
 *                    argv[0] = 程序自身路径 (如 "./beepApp")
 *                    argv[1] = 设备文件路径 (如 "/dev/beep")
 *                    argv[2] = 控制命令     (如 "1" 开 或 "0" 关)
 * @return 			: 0 成功;其他 失败
 *
 * 【整体流程】
 * 1. 检查参数数量是否正确（必须是 3 个）
 * 2. 打开 /dev/beep 设备文件
 * 3. 将用户输入的命令（"0" 或 "1"）写入设备文件
 * 4. 关闭设备文件
 *
 * 【与 05_gpioled 的 ledApp.c 对比】
 * 本应用程序比 ledApp.c 简洁很多，原因：
 * - ledApp.c 中包含了 read() 读取 LED 状态的逻辑
 * - ledApp.c 使用了循环读取或更复杂的交互方式
 * - 本程序只做最核心的事：打开设备 → 写入命令 → 关闭设备
 *
 * 【使用示例】
 *   ./beepApp /dev/beep 1    ← 打开蜂鸣器
 *   ./beepApp /dev/beep 0    ← 关闭蜂鸣器
 */
int main(int argc, char *argv[]) {
  int fd, retvalue;
  char *filename;
  unsigned char databuf[1]; /* 存储要发送给驱动的 1 字节控制命令 */

  /* 参数校验：必须传入 3 个参数（程序名 + 设备路径 + 开关命令） */
  if (argc != 3) {
    printf("Error Usage!\r\n");
    return -1;
  }

  filename = argv[1]; /* 获取设备文件路径，如 "/dev/beep" */

  /* 打开 beep 设备文件
   * O_RDWR 表示以读写模式打开。
   * open() 系统调用会触发内核中 beep_fops.open (即 beep_open 函数)。
   * 返回文件描述符 fd，后续通过 fd 对设备进行读写操作。 */
  fd = open(filename, O_RDWR);
  if (fd < 0) {
    printf("file %s open failed!\r\n", argv[1]);
    return -1;
  }

  /* 将命令行参数（字符串 "0" 或 "1"）转换为整数，存入缓冲区
   * atoi("1") → 1 = BEEPON  (开蜂鸣器)
   * atoi("0") → 0 = BEEPOFF (关蜂鸣器) */
  databuf[0] = atoi(argv[2]); /* 要执行的操作：打开或关闭 */

  /* 向 /dev/beep 设备文件写入 1 字节数据
   * write() 系统调用会触发内核中 beep_fops.write (即 beep_write 函数)。
   * beep_write 内部会调用 gpio_set_value() 来控制蜂鸣器 GPIO 引脚电平。
   *
   * 数据传递链路：
   *   用户空间 databuf → copy_from_user() → 内核空间 databuf → gpio_set_value()
   */
  retvalue = write(fd, databuf, sizeof(databuf));
  if (retvalue < 0) {
    printf("BEEP Control Failed!\r\n");
    close(fd);
    return -1;
  }

  /* 关闭设备文件
   * close() 系统调用会触发内核中 beep_fops.release (即 beep_release 函数)。 */
  retvalue = close(fd); /* 关闭文件 */
  if (retvalue < 0) {
    printf("file %s close failed!\r\n", argv[1]);
    return -1;
  }
  return 0;
}
