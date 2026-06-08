/*
 * ============================================================================
 * 【noblockioApp.c —— 非阻塞 IO 测试应用程序】
 * ============================================================================
 *
 * 功能说明
 * ────────
 *   本应用配合 noblockio 驱动使用，演示两种非阻塞 IO 多路复用方式：
 *   · poll()  方式（被 #if 0 注释）
 *   · select() 方式（实际使用）
 *
 *   两者功能等价，都是告诉内核"帮我监视这些文件描述符，有数据了再通知我"。
 *
 * 🔑 关键区别对比（与前两个实验的 App）
 * ──────────────────────────────────────
 *   · 14_blockio/blockioApp.c：
 *     → open(path, O_RDWR)  ← 没有 O_NONBLOCK
 *     → read() 会阻塞（驱动里休眠）
 *     → while(1) { read(); }  直接循环读
 *
 *   · 本实验 noblockioApp.c：
 *     → open(path, O_RDWR | O_NONBLOCK)  ← 🔑 带 O_NONBLOCK
 *     → read() 不会阻塞（无数据返回 -EAGAIN）
 *     → while(1) { select(); if(就绪) read(); }  先问再读
 *
 * poll vs select 对比
 * ────────────────────
 *   ┌─────────┬─────────────────────────────┬────────────────────────────┐
 *   │         │        poll()               │       select()             │
 *   ├─────────┼─────────────────────────────┼────────────────────────────┤
 *   │ 数据结构│ struct pollfd 数组           │ fd_set 位图               │
 *   │ fd 上限 │ 无硬性限制                   │ FD_SETSIZE（通常 1024）   │
 *   │ 超时精度│ 毫秒（int 参数）            │ 微秒（struct timeval）     │
 *   │ 每次调用│ 传入 pollfd 数组            │ 需重新 FD_ZERO/FD_SET     │
 *   │ 效率    │ O(n) 遍历                   │ O(n) 遍历                 │
 *   │ 适用场景│ 监视少量 fd                 │ 监视少量 fd               │
 *   └─────────┴─────────────────────────────┴────────────────────────────┘
 *   ⚠️ 对于大量并发连接（如网络服务器），应使用 epoll（Linux 特有）
 *
 * 使用方法
 * ────────
 *   交叉编译：arm-linux-gnueabihf-gcc noblockioApp.c -o noblockioApp
 *   运行：    ./noblockioApp /dev/noblockio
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
#include "poll.h"			/* poll() 函数和 struct pollfd、POLLIN 等宏 */
#include "sys/select.h"		/* select() 函数 */
#include "sys/time.h"		/* struct timeval（select 超时用） */
#include "linux/ioctl.h"
/***************************************************************
Copyright © ALIENTEK Co., Ltd. 1998-2029. All rights reserved.
文件名		: noblockApp.c
作者	  	: 左忠凯
版本	   	: V1.0
描述	   	: 非阻塞访问测试APP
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
	struct pollfd fds;			/* poll 方式使用的结构体 */
	fd_set readfds;				/* select 方式使用的文件描述符集合 */
	struct timeval timeout;		/* select 方式使用的超时结构体 */
	unsigned char data;

	if (argc != 2) {
		printf("Error Usage!\r\n");
		return -1;
	}

	/* 🔑🔑🔑 以非阻塞方式打开设备 🔑🔑🔑
	 *
	 * O_NONBLOCK 标志的作用：
	 *   · 打开时：设置 file->f_flags 的 O_NONBLOCK 位
	 *   · 读取时：驱动 read() 检查此标志，无数据则返回 -EAGAIN
	 *   · 不设此标志：驱动 read() 走阻塞路径（wait_event_interruptible）
	 *
	 * 这个标志从 open() 传入 → 存储在 struct file 的 f_flags 中
	 * → 在每次 read()/write() 调用时，驱动通过 filp->f_flags 读取
	 */
	filename = argv[1];
	fd = open(filename, O_RDWR | O_NONBLOCK);	/* 非阻塞访问 */
	if (fd < 0) {
		printf("Can't open file %s\r\n", filename);
		return -1;
	}

#if 0
	/* ================================================================
	 * 方式一：使用 poll() 系统调用
	 * ================================================================
	 *
	 * poll() 函数原型：
	 *   int poll(struct pollfd *fds, nfds_t nfds, int timeout);
	 *
	 * 参数说明：
	 *   fds    ：pollfd 结构体数组，每个元素描述一个要监视的 fd
	 *   nfds   ：数组元素个数
	 *   timeout：超时时间（毫秒），-1 表示永久等待，0 表示立即返回
	 *
	 * struct pollfd {
	 *     int   fd;      // 要监视的文件描述符
	 *     short events;  // 要监视的事件（输入）
	 *     short revents; // 实际发生的事件（输出，由内核填写）
	 * };
	 *
	 * 返回值：
	 *   > 0：就绪的 fd 个数
	 *   = 0：超时，没有任何 fd 就绪
	 *   < 0：出错
	 */
	/* 构造结构体 */
	fds.fd = fd;			/* 监视我们的设备 fd */
	fds.events = POLLIN;	/* 监视"可读"事件 */
		
	while (1) {
		ret = poll(&fds, 1, 500);	/* 监视 1 个 fd，超时 500ms */
		if (ret) {	/* 数据有效（ret > 0，有 fd 就绪） */
			ret = read(fd, &data, sizeof(data));
			if(ret < 0) {
				/* 读取错误 */
			} else {
				if(data)
					printf("key value = %d \r\n", data);
			} 	
		} else if (ret == 0) { 	/* 超时 */
			/* 用户自定义超时处理
			 * 例如：可以在此刷新 LED 状态、检查看门狗等
			 */
		} else if (ret < 0) {	/* 错误 */
			/* 用户自定义错误处理 */
		}
	}
#endif

	/* ================================================================
	 * 方式二：使用 select() 系统调用（实际使用的方式）
	 * ================================================================
	 *
	 * select() 函数原型：
	 *   int select(int nfds, fd_set *readfds, fd_set *writefds,
	 *              fd_set *exceptfds, struct timeval *timeout);
	 *
	 * 参数说明：
	 *   nfds     ：最大的 fd 值 + 1（内核据此确定遍历范围）
	 *   readfds  ：监视"可读"的 fd 集合
	 *   writefds ：监视"可写"的 fd 集合（此处不用，传 NULL）
	 *   exceptfds：监视"异常"的 fd 集合（此处不用，传 NULL）
	 *   timeout  ：超时时间（NULL 表示永久等待）
	 *
	 * fd_set 操作宏：
	 *   FD_ZERO(&set)    ：清空集合
	 *   FD_SET(fd, &set) ：将 fd 加入集合
	 *   FD_CLR(fd, &set) ：将 fd 从集合中移除
	 *   FD_ISSET(fd, &set)：检查 fd 是否在集合中（是否就绪）
	 *
	 * 返回值：
	 *   > 0：就绪的 fd 个数
	 *   = 0：超时
	 *   < 0：出错
	 *
	 * ⚠️ 注意：select 返回后会修改 fd_set 和 timeout！
	 *    所以每次循环都必须重新设置 FD_ZERO/FD_SET 和 timeout。
	 */
	while (1) {	
		/* 每次循环都要重新初始化 fd_set 和 timeout！
		 * 因为 select() 返回后会修改这些参数：
		 *   · readfds 被修改为"就绪"的 fd 集合
		 *   · timeout 被修改为"剩余"的时间
		 */
		FD_ZERO(&readfds);			/* 清空 fd 集合 */
		FD_SET(fd, &readfds);		/* 将设备 fd 加入监视集合 */

		/* 构造超时时间 */
		timeout.tv_sec = 0;			/* 秒 */
		timeout.tv_usec = 500000;	/* 微秒，500000us = 500ms */

		/* 调用 select，阻塞等待最长 500ms
		 *
		 * select 内部流程（简化）：
		 * 1. 遍历 readfds 中的每个 fd，调用驱动的 .poll() 函数
		 * 2. 驱动的 .poll() 通过 poll_wait() 注册等待队列
		 * 3. 如果没有就绪的 fd → 进程在等待队列上休眠
		 * 4. 被唤醒或超时后，再次遍历所有 .poll() 收集结果
		 * 5. 返回就绪 fd 数量
		 */
		ret = select(fd + 1, &readfds, NULL, NULL, &timeout);
		switch (ret) {
			case 0: 	/* 超时（500ms 内没有按键事件）*/
				/* 用户自定义超时处理 */
				break;
			case -1:	/* 错误（如被信号中断）*/
				/* 用户自定义错误处理 */
				break;
			default:  /* 可以读取数据（ret > 0，有 fd 就绪）*/
				/* 再次确认是我们的 fd 就绪了 */
				if(FD_ISSET(fd, &readfds)) {
					/* 此时调用 read() 肯定能读到数据（驱动 .poll 已返回 POLLIN）
					 * 因为 O_NONBLOCK，如果意外无数据也会立即返回 -EAGAIN
					 */
					ret = read(fd, &data, sizeof(data));
					if (ret < 0) {
						/* 读取错误 */
					} else {
						if (data)
							printf("key value=%d\r\n", data);
					}
				}
				break;
		}	
	}

	close(fd);
	return ret;
}
