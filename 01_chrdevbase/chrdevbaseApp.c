/*
 * ╔═══════════════════════════════════════════════════════════════════════════╗
 * ║            用户空间测试程序 —— chrdevbase 驱动的测试 APP                   ║
 * ║                                                                         ║
 * ║  本文件是一个普通的 Linux 用户空间程序（不是驱动！不在内核中运行！）。      ║
 * ║  它的作用是：通过 open / read / write / close 操作 /dev/chrdevbase        ║
 * ║  设备文件，来测试我们写的 chrdevbase 内核驱动是否工作正常。               ║
 * ║                                                                         ║
 * ║  使用方法（在开发板上执行）：                                              ║
 * ║    ./chrdevbaseApp /dev/chrdevbase 1    → 从驱动读取数据                  ║
 * ║    ./chrdevbaseApp /dev/chrdevbase 2    → 向驱动写入数据                  ║
 * ╚═══════════════════════════════════════════════════════════════════════════╝
 *
 * ┌──────────────────────────────────────────────────────────────────────┐
 * │               用户程序和驱动的交互全景图                              │
 * ├──────────────────────────────────────────────────────────────────────┤
 * │                                                                    │
 * │  【用户空间 - 本文件运行在这里】                                     │
 * │                                                                    │
 * │    chrdevbaseApp                                                   │
 * │      │                                                             │
 * │      ├─ open("/dev/chrdevbase")   → fd                             │
 * │      ├─ read(fd, readbuf, 50)    → 收到 "kernel data!"            │
 * │      ├─ write(fd, writebuf, 50)  → 发送 "usr data!"              │
 * │      └─ close(fd)                                                  │
 * │                                                                    │
 * │  ─ ─ ─ ─ ─ ─ 系统调用边界（用户空间 ↔ 内核空间）─ ─ ─ ─ ─ ─ ─    │
 * │                                                                    │
 * │  【内核空间 - chrdevbase.ko 驱动运行在这里】                        │
 * │                                                                    │
 * │    chrdevbase_open()                                               │
 * │    chrdevbase_read()   → copy_to_user("kernel data!")             │
 * │    chrdevbase_write()  → copy_from_user → printk("usr data!")     │
 * │    chrdevbase_release()                                            │
 * │                                                                    │
 * └──────────────────────────────────────────────────────────────────────┘
 *
 * ┌──────────────────────────────────────────────────────────────────────┐
 * │               完整的测试步骤（在开发板上操作）                        │
 * ├──────────────────────────────────────────────────────────────────────┤
 * │                                                                    │
 * │  1. 加载驱动模块                                                   │
 * │     # insmod chrdevbase.ko                                         │
 * │     → 终端会打印 "chrdevbase init!" （来自驱动的 printk）          │
 * │                                                                    │
 * │  2. 查看驱动是否注册成功                                            │
 * │     # cat /proc/devices | grep chrdevbase                          │
 * │     → 应该看到 "200 chrdevbase"                                    │
 * │                                                                    │
 * │  3. 手动创建设备节点（因为用了旧式 register_chrdev，不自动创建）     │
 * │     # mknod /dev/chrdevbase c 200 0                                │
 * │       ↑         ↑            ↑  ↑  ↑                               │
 * │       │         │            │  │  └─ 次设备号 = 0                  │
 * │       │         │            │  └──── 主设备号 = 200                │
 * │       │         │            └─────── c = 字符设备                  │
 * │       │         └──────────────────── 设备文件路径                  │
 * │       └────────────────────────────── 创建设备节点的命令             │
 * │                                                                    │
 * │  4. 运行测试程序（读取）                                            │
 * │     # ./chrdevbaseApp /dev/chrdevbase 1                            │
 * │     → 程序打印 "read data:kernel data!"                            │
 * │     → 内核日志打印 "kernel senddata ok!"                           │
 * │                                                                    │
 * │  5. 运行测试程序（写入）                                            │
 * │     # ./chrdevbaseApp /dev/chrdevbase 2                            │
 * │     → 内核日志打印 "kernel recevdata:usr data!"                    │
 * │                                                                    │
 * │  6. 卸载驱动模块                                                   │
 * │     # rmmod chrdevbase                                             │
 * │     → 终端会打印 "chrdevbase exit!"                                │
 * │                                                                    │
 * └──────────────────────────────────────────────────────────────────────┘
 */

/* =========================================================================
 *  【头文件】—— 用户空间程序使用的标准 C 库头文件
 * =========================================================================
 *
 *  注意：这些是用户空间的头文件（标准 C 库），不是内核头文件！
 *  驱动程序（内核空间）用的是 <linux/xxx.h>，
 *  而测试程序（用户空间）用的是标准的 <stdio.h> 等。
 *
 *  二者不能混用！用户空间程序不能 #include <linux/xxx.h>，
 *  内核驱动也不能 #include <stdio.h>。
 */
#include "stdio.h"      /* printf() —— 用户空间的打印函数                    */
                         /* （驱动中用 printk，用户程序中用 printf）           */
#include "unistd.h"      /* read(), write(), close() 等 POSIX 系统调用        */
                         /* 这些函数最终会通过系统调用进入内核空间             */
#include "sys/types.h"   /* 系统数据类型: pid_t, size_t, ssize_t 等           */
#include "sys/stat.h"    /* 文件状态相关: struct stat, 文件权限常量等          */
#include "fcntl.h"       /* open() 函数 和 O_RDWR 等文件打开标志              */
                         /* O_RDWR = 以读写方式打开                           */
                         /* O_RDONLY = 只读, O_WRONLY = 只写                   */
#include "stdlib.h"      /* atoi() —— 把字符串转换为整数（"1" → 1）           */
#include "string.h"      /* memcpy() —— 内存拷贝函数                          */
/***************************************************************
Copyright © ALIENTEK Co., Ltd. 1998-2029. All rights reserved.
文件名		: chrdevbaseApp.c
作者	  	: 左忠凯
版本	   	: V1.0
描述	   	: chrdevbase驱测试APP。
其他	   	: 使用方法：./chrdevbase /dev/chrdevbase <1>|<2>
  			 argv[2] 1:读文件
  			 argv[2] 2:写文件		
论坛 	   	: www.openedv.com
日志	   	: 初版V1.0 2019/1/30 左忠凯创建
***************************************************************/

/*
 * 要发送给驱动的测试数据。
 * 当用户选择"写入"操作时，这个字符串会通过 write() 系统调用
 * 传递到内核空间，最终被驱动的 chrdevbase_write() 函数接收并打印。
 */
static char usrdata[] = {"usr data!"};

/*
 * =========================================================================
 *  main 函数 —— 程序入口
 * =========================================================================
 *
 *  【命令行参数 argc / argv 快速入门】
 *
 *  当你在终端输入：
 *    ./chrdevbaseApp /dev/chrdevbase 1
 *
 *  操作系统会把这行命令拆成 3 个字符串，传给 main 函数：
 *    argc = 3            （参数个数）
 *    argv[0] = "./chrdevbaseApp"      （程序自身的名字）
 *    argv[1] = "/dev/chrdevbase"      （要操作的设备文件路径）
 *    argv[2] = "1"                    （操作类型：1=读, 2=写）
 *
 *  所以 argc != 3 说明用户输入的参数个数不对，需要提示用法。
 */
int main(int argc, char *argv[])
{
	int fd, retvalue;
	char *filename;
	char readbuf[100], writebuf[100];

	/* ─── 步骤 1：检查命令行参数 ─── */
	/*
	 *  argc 必须等于 3，表示必须提供：程序名 + 设备路径 + 操作类型
	 *  如果参数不对，打印错误信息并退出。
	 */
	if(argc != 3){
		printf("Error Usage!\r\n");
		return -1;
	}

	/*
	 *  argv[1] 就是设备文件的路径，例如 "/dev/chrdevbase"
	 *  保存到 filename 变量中，后面 open 时使用。
	 */
	filename = argv[1];

	/* ─── 步骤 2：打开设备文件 ─── */
	/*
	 *  open(文件路径, 打开标志) 是一个 POSIX 系统调用。
	 *
	 *  对于设备文件 /dev/chrdevbase：
	 *    1. 操作系统在内核中找到这个文件的 inode
	 *    2. 从 inode 中取出主设备号 200
	 *    3. 根据主设备号找到我们注册的 chrdevbase 驱动
	 *    4. 调用驱动的 chrdevbase_open() 函数
	 *    5. 返回一个文件描述符 fd（一个非负整数，如 3, 4, 5...）
	 *
	 *  O_RDWR：以读写方式打开（既能 read 也能 write）
	 *
	 *  fd < 0 表示打开失败，可能的原因：
	 *    - /dev/chrdevbase 不存在（忘了 mknod）
	 *    - 驱动没有加载（忘了 insmod）
	 *    - 权限不够（需要 root 或 sudo）
	 *
	 *  【什么是文件描述符 fd？】
	 *  fd 就是一个整数索引，每个进程有一张"打开文件表"，
	 *  fd 就是这个表的下标。通过 fd 可以找到对应的文件信息。
	 *  标准输入 = 0, 标准输出 = 1, 标准错误 = 2，
	 *  所以 open 返回的 fd 通常从 3 开始。
	 */
	fd  = open(filename, O_RDWR);
	if(fd < 0){
		printf("Can't open file %s\r\n", filename);
		return -1;
	}

	/* ─── 步骤 3a：读取操作（argv[2] == "1"）─── */
	/*
	 *  atoi(argv[2]) 把字符串 "1" 转换为整数 1。
	 *
	 *  如果用户输入了 1，执行读取操作：
	 *    read(fd, readbuf, 50) 从设备中读取 50 字节数据到 readbuf
	 *
	 *  调用链：
	 *    read(fd, readbuf, 50)                    [用户空间]
	 *      → sys_read()                           [系统调用]
	 *        → chrdevbase_read(filp, buf, 50, ...) [驱动]
	 *          → copy_to_user(buf, readbuf, 50)   [内核→用户]
	 *
	 *  读取成功后，readbuf 中就有了驱动发来的 "kernel data!" 字符串，
	 *  用 printf 打印出来验证。
	 */
	if(atoi(argv[2]) == 1){ /* 从驱动文件读取数据 */
		retvalue = read(fd, readbuf, 50);
		if(retvalue < 0){
			printf("read file %s failed!\r\n", filename);
		}else{
			/*  读取成功，打印出读取成功的数据 */
			printf("read data:%s\r\n",readbuf);
		}
	}

	/* ─── 步骤 3b：写入操作（argv[2] == "2"）─── */
	/*
	 *  如果用户输入了 2，执行写入操作：
	 *
	 *  先把 usrdata ("usr data!") 拷贝到 writebuf 中，
	 *  然后通过 write(fd, writebuf, 50) 把数据发给驱动。
	 *
	 *  调用链：
	 *    write(fd, writebuf, 50)                     [用户空间]
	 *      → sys_write()                              [系统调用]
	 *        → chrdevbase_write(filp, buf, 50, ...)   [驱动]
	 *          → copy_from_user(writebuf, buf, 50)    [用户→内核]
	 *          → printk("kernel recevdata:usr data!") [打印到内核日志]
	 *
	 *  写入成功后，可以用 dmesg 命令在终端查看内核日志，
	 *  会看到 "kernel recevdata:usr data!" 这条信息。
	 */
	if(atoi(argv[2]) == 2){
 	/* 向设备驱动写数据 */
		memcpy(writebuf, usrdata, sizeof(usrdata));
		retvalue = write(fd, writebuf, 50);
		if(retvalue < 0){
			printf("write file %s failed!\r\n", filename);
		}
	}

	/* ─── 步骤 4：关闭设备 ─── */
	/*
	 *  close(fd) 关闭文件描述符。
	 *
	 *  调用链：
	 *    close(fd)              [用户空间]
	 *      → sys_close()        [系统调用]
	 *        → chrdevbase_release(inode, filp)  [驱动]
	 *
	 *  关闭后：
	 *    - fd 不再有效（再次 read/write 会报错）
	 *    - 模块引用计数 -1
	 *    - 驱动的 release 函数被调用（本例中什么也没做）
	 *
	 *  【好习惯】用完文件一定要 close！
	 *  如果不 close：
	 *    - 文件描述符泄漏（进程的 fd 表有上限，默认 1024）
	 *    - 模块引用计数不归零，无法 rmmod 卸载驱动
	 */
	retvalue = close(fd);
	if(retvalue < 0){
		printf("Can't close file %s\r\n", filename);
		return -1;
	}

	return 0;
}
