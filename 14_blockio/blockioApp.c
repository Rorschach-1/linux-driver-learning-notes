/*
 * ============================================================================
 * 【blockioApp.c —— 阻塞 IO 测试应用程序】
 * ============================================================================
 *
 * 功能说明
 * ────────
 *   本应用配合 blockio 驱动使用，通过阻塞方式读取按键值。
 *
 *   与 13_irq 的 irqApp.c 相比，代码结构几乎相同：
 *   while(1) 循环中调用 read() 读取按键数据。
 *
 *   🔑 关键区别：
 *   · 在 13_irq 中，驱动的 read() 是非阻塞的：
 *     → 没有按键时立即返回错误值，应用层 while(1) 不停轮询
 *     → CPU 被 100% 占用，效率极低
 *
 *   · 在 14_blockio 中，驱动的 read() 是阻塞的：
 *     → 没有按键时，驱动会让进程休眠（schedule()）
 *     → 应用层的 read() 调用会"卡住"，进程不消耗 CPU
 *     → 直到按键事件发生，驱动唤醒进程，read() 才返回
 *
 *   虽然应用层代码看起来一样（都是 while + read），但底层行为完全不同！
 *   这就是 **阻塞 IO** 的核心优势：对应用层透明，无需修改应用代码，
 *   仅通过驱动层实现即可大幅提升效率。
 *
 * 使用方法
 * ────────
 *   交叉编译：arm-linux-gnueabihf-gcc blockioApp.c -o blockioApp
 *   运行：    ./blockioApp /dev/blockio
 *   停止：    按 Ctrl+C 发送 SIGINT 信号
 *             → 驱动中的 signal_pending(current) 会检测到信号
 *             → read() 返回 -ERESTARTSYS，应用层 read 返回 -1
 *
 * 验证阻塞效果
 * ──────────────
 *   1. 运行 App 后，在串口终端执行：top 或 ps aux
 *      → 观察 blockioApp 的 CPU 占用率应接近 0%（阻塞休眠中）
 *   2. 按下开发板上的 KEY0 按键
 *      → 终端打印 "key value = 0x1"
 *   3. 对比 13_irq 的 irqApp，其 CPU 占用率接近 100%（忙轮询）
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
#include "linux/ioctl.h"
/***************************************************************
Copyright © ALIENTEK Co., Ltd. 1998-2029. All rights reserved.
文件名		: blockApp.c
作者	  	: 左忠凯
版本	   	: V1.0
描述	   	: 阻塞访问测试APP
其他	   	: 无
使用方法	：./blockApp /dev/blockio 打开测试App
论坛 	   	: www.openedv.com
日志	   	: 初版V1.0 2019/9/8 左忠凯创建
***************************************************************/

/*
 * @description		: main主程序
 * @param - argc 	: argv数组元素个数
 * @param - argv 	: 具体参数
 * @return 			: 0 成功;其他 失败
 */
int main(int argc, char *argv[])
{
	int fd;
	int ret = 0;
	char *filename;
	unsigned char data;

	/* 参数校验 */
	if (argc != 2) {
		printf("Error Usage!\r\n");
		return -1;
	}

	/* 打开设备文件
	 * O_RDWR：以读写方式打开
	 * 此时驱动的 imx6uirq_open() 会被调用
	 */
	filename = argv[1];
	fd = open(filename, O_RDWR);
	if (fd < 0) {
		printf("Can't open file %s\r\n", filename);
		return -1;
	}

	/* ===== 主循环：阻塞方式读取按键值 =====
	 *
	 * read(fd, &data, sizeof(data)) 调用流程：
	 *   1. 系统调用进入内核
	 *   2. VFS 层通过 file_operations 找到 imx6uirq_read()
	 *   3. imx6uirq_read() 检查 releasekey：
	 *      · == 0（无按键）→ 进程休眠，read() 不返回（阻塞在此处）
	 *      · != 0（有按键）→ 读取键值，read() 返回 0
	 *   4. read() 的返回值：
	 *      · 0  ：成功读取（驱动返回 0，应用层 ret = 0 但 data 有数据）
	 *      · < 0：出错（可能是信号打断、数据无效等）
	 *
	 * ⚠️ 注意：虽然代码结构和非阻塞版本相同，但这里 read() 会真正"等待"。
	 *    在没有按键的情况下，进程在 read() 内部休眠，不会执行到 if/else 分支。
	 */
	while (1) {
		ret = read(fd, &data, sizeof(data));
		if (ret < 0) {  /* 数据读取错误或者无效 */
			/* 可能的错误情况：
			 * · -ERESTARTSYS：被信号中断（如 Ctrl+C）
			 * · -EINVAL：数据无效（按键状态异常）
			 * · -EFAULT：copy_to_user 失败（极少见）
			 *
			 * 这里没有做特殊处理，继续循环。
			 * 生产环境建议：根据 errno 判断是否应该退出。
			 */
		} else {		/* 数据读取正确 */
			if (data)	/* 读取到有效数据（键值非 0） */
				printf("key value = %#X\r\n", data);
		}
	}
	close(fd);
	return ret;
}
