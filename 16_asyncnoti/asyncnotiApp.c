/*
 * ============================================================================
 * 【asyncnotiApp.c —— 异步通知测试应用程序】
 * ============================================================================
 *
 * 功能说明
 * ────────
 *   本应用配合 asyncnoti 驱动使用，演示异步通知（信号驱动 IO）方式。
 *
 *   与前几个实验的 App 完全不同的工作模式：
 *   · 14_blockio App ：while(1) { read(); }  —— 主循环阻塞在 read 中
 *   · 15_noblockio App：while(1) { select(); read(); } —— 主循环轮询
 *   · 本实验 App     ：while(1) { sleep(2); }  —— 主循环什么都不做！
 *                       数据到来时由信号处理函数自动处理
 *
 *   这才是真正的"异步"：应用层完全不需要主动去查询数据，
 *   驱动有数据时会通过 SIGIO 信号"打断"应用层，自动调用信号处理函数。
 *
 * 应用层三步设置（缺一不可！）
 * ──────────────────────────
 *
 *   ┌────┬──────────────────────────────────┬──────────────────────────┐
 *   │步骤│           应用层代码              │         作用              │
 *   ├────┼──────────────────────────────────┼──────────────────────────┤
 *   │ 1  │ signal(SIGIO, handler)           │ 注册 SIGIO 信号处理函数  │
 *   │ 2  │ fcntl(fd, F_SETOWN, getpid())    │ 设置"谁来接收信号"       │
 *   │ 3  │ fcntl(fd, F_SETFL, flags|FASYNC) │ 开启异步通知             │
 *   └────┴──────────────────────────────────┴──────────────────────────┘
 *
 *   ⚠️ 步骤 3 是触发驱动 .fasync 回调的关键！
 *   当 fcntl 设置 FASYNC 标志时，内核检测到 f_flags 中 FASYNC 位的变化，
 *   自动调用驱动的 .fasync() → fasync_helper() → 注册进程到 async_queue
 *
 * 使用方法
 * ────────
 *   交叉编译：arm-linux-gnueabihf-gcc asyncnotiApp.c -o asyncnotiApp
 *   运行：    ./asyncnotiApp /dev/asyncnoti
 *   测试：    按下 KEY0，终端打印 "sigio signal! key value=1"
 *   停止：    按 Ctrl+C（发送 SIGINT，默认终止进程）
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
#include "poll.h"
#include "sys/select.h"
#include "sys/time.h"
#include "linux/ioctl.h"
#include "signal.h"		/* 🔑 信号处理相关：signal()、SIGIO 等 */
/***************************************************************
Copyright © ALIENTEK Co., Ltd. 1998-2029. All rights reserved.
文件名		: asyncnotiApp.c
作者	  	: 左忠凯
版本	   	: V1.0
描述	   	: 异步通知测试APP
其他	   	: 无
使用方法	：./asyncnotiApp /dev/asyncnoti 打开测试App
论坛 	   	: www.openedv.com
日志	   	: 初版V1.0 2019/8/13 左忠凯创建
***************************************************************/

/* 全局文件描述符
 * 必须是全局的，因为信号处理函数 sigio_signal_func 需要使用它来 read()
 * 信号处理函数的原型是固定的 void handler(int signum)，
 * 无法通过参数传递 fd，所以只能用全局变量
 */
static int fd = 0;	/* 文件描述符 */

/* ===================== SIGIO 信号处理函数 =====================
 *
 * 🔑 这是异步通知的核心：当驱动调用 kill_fasync() 发出 SIGIO 信号后，
 *    内核会"打断"应用层当前正在执行的代码（比如 sleep），
 *    跳转到这个信号处理函数中执行。
 *
 * 执行完毕后，会自动回到被打断的位置继续执行。
 *
 * ⚠️ 信号处理函数中的注意事项：
 * 1. 应尽量简短，避免执行耗时操作
 * 2. 只能调用"异步信号安全"（async-signal-safe）的函数
 *    · 安全的：read, write, printf（在简单场景下通常可以）
 *    · 不安全的：malloc, free, 某些 C 库函数
 * 3. 不要在信号处理函数中执行复杂的数据结构操作
 *
 * @param - signum ：信号编号（这里固定是 SIGIO = 29）
 */
static void sigio_signal_func(int signum)
{
	int err = 0;
	unsigned int keyvalue = 0;

	/* 在信号处理函数中读取按键值
	 * 此时驱动中的 releasekey 已经被设置为 1（由 timer_function 完成），
	 * 所以 read() 能立即读到数据，不会阻塞。
	 */
	err = read(fd, &keyvalue, sizeof(keyvalue));
	if(err < 0) {
		/* 读取错误 */
	} else {
		printf("sigio signal! key value=%d\r\n", keyvalue);
	}
}

/*
 * @description		: main主程序
 * @param - argc 	: argv数组元素个数
 * @param - argv 	: 具体参数
 * @return 			: 0 成功;其他 失败
 */
int main(int argc, char *argv[])
{
	int flags = 0;
	char *filename;

	if (argc != 2) {
		printf("Error Usage!\r\n");
		return -1;
	}

	/* 打开设备文件
	 * 注意：这里用 O_RDWR（不带 O_NONBLOCK），
	 * 因为异步通知模式下，read() 是在信号处理函数中调用的，
	 * 此时数据已经就绪，所以不需要非阻塞标志。
	 */
	filename = argv[1];
	fd = open(filename, O_RDWR);
	if (fd < 0) {
		printf("Can't open file %s\r\n", filename);
		return -1;
	}

	/* ===== 🔑 步骤 1：注册 SIGIO 信号处理函数 =====
	 *
	 * signal(signum, handler) 函数说明：
	 *   · signum  ：要捕获的信号编号（SIGIO = 29）
	 *   · handler ：信号到来时执行的回调函数
	 *
	 * SIGIO 是 Linux 中专门用于异步 IO 通知的信号。
	 * 当驱动调用 kill_fasync() 时，内核会向本进程发送 SIGIO，
	 * 然后自动调用我们注册的 sigio_signal_func。
	 *
	 * 也可以用更现代的 sigaction() 替代 signal()，
	 * sigaction 提供更精确的信号控制（如信号掩码、SA_RESTART 等）。
	 */
	signal(SIGIO, sigio_signal_func);
	
	/* ===== 🔑 步骤 2：设置文件的属主进程 =====
	 *
	 * fcntl(fd, F_SETOWN, pid) 告诉内核：
	 * "当这个 fd 上有异步事件时，把 SIGIO 信号发给 pid 这个进程"
	 *
	 * getpid() 返回当前进程的 PID。
	 *
	 * 为什么需要这一步？
	 * 因为一个设备可能被多个进程打开，内核需要知道信号该发给谁。
	 * F_SETOWN 就是告诉内核"发给我"。
	 */
	fcntl(fd, F_SETOWN, getpid());		/* 设置当前进程接收SIGIO信号 	*/

	/* ===== 🔑 步骤 3：开启文件的异步通知功能 =====
	 *
	 * 这一步是触发驱动 .fasync 回调的关键操作：
	 *
	 * 1. fcntl(fd, F_GETFL) 获取当前文件状态标志（如 O_RDWR 等）
	 * 2. fcntl(fd, F_SETFL, flags | FASYNC) 将 FASYNC 位置 1
	 *
	 * 当 f_flags 中 FASYNC 位 从 0 变为 1 时，
	 * 内核会自动调用驱动的 .fasync() 回调函数：
	 *   → imx6uirq_fasync(fd, filp, 1)   ← on=1 表示"开启"
	 *   → fasync_helper(fd, filp, 1, &async_queue)
	 *   → 将当前进程添加到 async_queue 链表中
	 *
	 * 从此以后，驱动每次调用 kill_fasync()，
	 * 内核就会向本进程发送 SIGIO 信号。
	 */
	flags = fcntl(fd, F_GETFL);			/* 获取当前的进程状态 			*/
	fcntl(fd, F_SETFL, flags | FASYNC);	/* 设置进程启用异步通知功能 	*/	

	/* ===== 主循环：什么都不做，等待信号 =====
	 *
	 * 🔑 这就是异步通知的魅力所在！
	 *
	 * 应用层主循环可以做任何事情（这里简单地 sleep），
	 * 完全不需要主动查询设备状态。
	 *
	 * 当按键事件发生时：
	 *   1. 驱动发送 SIGIO 信号
	 *   2. 内核打断 sleep()，跳转到 sigio_signal_func()
	 *   3. 信号处理函数执行完毕后，sleep() 可能返回（被信号中断）
	 *   4. while(1) 继续下一轮 sleep(2)
	 *
	 * 与 14_blockio 的 while(1){read()} 对比：
	 *   · blockio：进程"卡在" read() 里等数据
	 *   · asyncnoti：进程在 sleep() 里休息，有数据时被"叫醒"处理
	 *   两者 CPU 占用都很低，但异步通知模式下主循环可以自由做其他工作。
	 */
	while(1) {
		sleep(2);
	}

	close(fd);
	return 0;
}
