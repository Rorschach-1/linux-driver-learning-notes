/*
 * ╔═══════════════════════════════════════════════════════════════════════════╗
 * ║         Linux 驱动并发与竞争 —— 基于原子操作（Atomic）的互斥访问例程          ║
 * ║                                                                         ║
 * ║  本文件是 Linux 驱动并发控制的 **第一个例程**（整体第七个例程）。             ║
 * ║  主要解决：多个应用程序同时打开并操作同一个设备文件时导致的"并发与竞争"  ║
 * ║  问题。本例通过**原子变量（atomic_t）**实现一次只允许一个 App 占用 LED。   ║
 * ╚═══════════════════════════════════════════════════════════════════════════╝
 *
 * ┌──────────────────────────────────────────────────────────────────────┐
 * │           背景知识：Linux 驱动中的并发与竞争                             │
 * ├──────────────────────────────────────────────────────────────────────┤
 * │                                                                    │
 * │  【什么是并发与竞争？】                                              │
 * │    Linux 是多任务操作系统，存在多进程并发、抢占、多核（SMP）核间竞争、  │
 * │    中断打断等。当多个执行流同时访问相同的共享资源（这里是 LED 硬件）时， │
 * │    若不加限制，就会产生竞争导致硬件状态混乱。                          │
 * │                                                                    │
 * │  【解决思路：互斥访问（独占）】                                      │
 * │    最简单的独占控制：当 App A 打开 `/dev/gpioled` 占用了 LED 后，      │
 * │    App B 若也企图 open 开启 LED，驱动应拒绝并返回忙碌错误 `-EBUSY`。    │
 * │    直到 App A 释放（close）了设备，App B 才可以打开并使用。           │
 * │                                                                    │
 * └──────────────────────────────────────────────────────────────────────┘
 *
 * ┌──────────────────────────────────────────────────────────────────────┐
 * │           核心新知识点：原子操作（Atomic Operations）                   │
 * ├──────────────────────────────────────────────────────────────────────┤
 * │                                                                    │
 * │  【为什么不能直接用普通 C 语言整型变量（如 int lock = 1）作锁？】         │
 * │    C 语言中的 `lock--` 编译后包含三步：                                │
 * │      1. 读取 lock 的值到 CPU 寄存器                                    │
 * │      2. 在 CPU 寄存器中将值减 1                                       │
 * │      3. 将减 1 后的值写回内存 lock                                    │
 * │    在这三步执行期间，可能会被高优先级的进程抢占，或在多核 CPU 下被另一核  │
 * │    并发修改，从而导致锁状态失效（两进程同时以为自己拿到了锁）。         │
 * │                                                                    │
 * │  【原子操作的定义】                                                  │
 * │    原子操作是"不可分割"的操作。其在执行期间绝不会被任何其它事件打断，     │
 * │    在 ARM 架构中，底层主要通过 LDREX/STREX 独占加载与写回指令确保其原子性。│
 * │                                                                    │
 * │  【关键 API 说明】                                                  │
 * │    1. atomic_t：原子整型结构体，用于定义原子变量。                    │
 * │    2. atomic_set(v, i)：设置原子变量 v 的值为 i。                      │
 * │    3. atomic_dec_and_test(v)：将原子变量 v 的值减 1。                   │
 * │       - 若减完后值为 0，则返回 true (1)。                              │
 * │       - 若减完后值不为 0，则返回 false (0)。                           │
 * │    4. atomic_inc(v)：将原子变量 v 的值加 1。                          │
 * │                                                                    │
 * └──────────────────────────────────────────────────────────────────────┘
 *
 * ┌──────────────────────────────────────────────────────────────────────┐
 * │           原子变量互斥逻辑深度剖析（以 lock 初始值 1 为例）             │
 * ├──────────────────────────────────────────────────────────────────────┤
 * │                                                                    │
 * │  ★ App A 首次 open():                                               │
 * │    1. 调用 atomic_dec_and_test(&lock)；                             │
 * │       - 变量 lock 减 1（从 1 变为 0）；                              │
 * │       - 因结果为 0，函数返回 true (1)；                               │
 * │       - `!true` 为假，if 条件不成立，跳过 if 语句；                    │
 * │    2. 成功打开设备，lock 保持为 0。                                    │
 * │                                                                    │
 * │  ★ App B 随后 open() （此时 App A 尚未 close，lock 为 0）：            │
 * │    1. 调用 atomic_dec_and_test(&lock)；                             │
 * │       - 变量 lock 减 1（从 0 变为 -1）；                             │
 * │       - 因结果为 -1（不等于 0），函数返回 false (0)；                  │
 * │       - `!false` 为真，if 条件成立；                                  │
 * │    2. 执行 `atomic_inc(&lock)`：将 lock 从 -1 加回 0；                 │
 * │    3. 返回错误码 `-EBUSY`，App B 打开失败。                            │
 * │                                                                    │
 * │  ★ App A 调用 close() 释放：                                        │
 * │    1. 触发驱动 release 函数，执行 `atomic_inc(&lock)`；              │
 * │    2. lock 值从 0 恢复为 1。此时其他应用又可以打开了。                 │
 * │                                                                    │
 * └──────────────────────────────────────────────────────────────────────┘
 */

/* =========================================================================
 *  【准备工作 A】头文件包含
 * =========================================================================
 */
#include <linux/types.h>    /* 基本数据类型定义 */
#include <linux/kernel.h>   /* 内核基本服务，如 printk() */
#include <linux/delay.h>    /* 延时服务 */
#include <linux/ide.h>      /* 字符设备杂项定义 */
#include <linux/init.h>     /* __init 与 __exit 宏 */
#include <linux/module.h>   /* 模块宏定义 (MODULE_LICENSE) */
#include <linux/errno.h>    /* 错误码定义 */
#include <linux/gpio.h>     /* GPIO 子系统传统 API */
#include <linux/cdev.h>     /* 字符设备 cdev 结构及 API */
#include <linux/device.h>   /* 自动创建节点相关 class_create / device_create */
#include <linux/of.h>       /* 设备树节点解析 API */
#include <linux/of_address.h>/* 设备树内存映射 API */
#include <linux/of_gpio.h>  /* 设备树 GPIO 属性解析 API (of_get_named_gpio) */

#include <asm/mach/map.h>   /* 内存映射 */
#include <asm/uaccess.h>    /* copy_from_user / copy_to_user */
#include <asm/io.h>         /* I/O 读写 API */

/***************************************************************
Copyright © ALIENTEK Co., Ltd. 1998-2029. All rights reserved.
文件名		: atomic.c
作者	  	: 左忠凯
版本	   	: V1.0
描述	   	: 原子操作实验，使用原子变量来实现对实现设备的互斥访问
其他	   	: 无
论坛 	   	: www.openedv.com
日志	   	: 初版V1.0 2019/7/18 左忠凯创建
***************************************************************/

/* =========================================================================
 *  【准备工作 B】宏定义与常量
 * =========================================================================
 */
#define GPIOLED_CNT			1		  	/* 申请设备号个数 */
#define GPIOLED_NAME		"gpioled"	/* 设备节点名称 (/dev/gpioled) */
#define LEDOFF 				0			/* 关灯电平命令值 */
#define LEDON 				1			/* 开灯电平命令值 */

/* =========================================================================
 *  【核心结构】自定义设备结构体
 * =========================================================================
 */
struct gpioled_dev{
	dev_t devid;			/* 设备号 (32位) */
	struct cdev cdev;		/* 字符设备结构体 */
	struct class *class;	/* 设备类，用于自动建节点 */
	struct device *device;	/* 设备实例 */
	int major;				/* 主设备号 */
	int minor;				/* 次设备号 */
	struct device_node	*nd;/* 设备树中的 LED 设备节点 */
	int led_gpio;			/* LED 对应的 GPIO 编号 (从设备树获取) */
	atomic_t lock;			/* 原子变量：用作互斥锁，保护 LED 设备资源 */
};

struct gpioled_dev gpioled;	/* 定义全局独占式 LED 设备 */

/* =========================================================================
 *  【字符设备操作函数】file_operations 成员实现
 * =========================================================================
 */

/**
 * @description		: 打开设备，在此函数中做互斥检查
 * @param - inode 	: 传递给驱动的 inode 指针
 * @param - filp 	: 设备文件指针
 * @return 			: 0 成功; -EBUSY 设备已被占用，打开失败
 */
static int led_open(struct inode *inode, struct file *filp)
{
	/* 
	 * 【互斥锁检查核心逻辑】
	 * 1. atomic_dec_and_test 对 lock 变量进行原子性自减 1 操作。
	 *    - 如果 lock 初始值为 1，自减后变为 0，返回结果为 1 (真)，!1 为假，if 条件不成立，表示设备未被占用。
	 *    - 如果 lock 初始值为 0 (已被占用)，自减后变为 -1，返回结果为 0 (假)，!0 为真，if 条件成立。
	 */
	if (!atomic_dec_and_test(&gpioled.lock)) {
		/* 
		 * 如果被占用：
		 * 必须调用 atomic_inc 将 lock 值从 -1 加回 0，恢复锁的占用状态。
		 * 否则，若多个进程同时尝试打开，lock 会一直累减（-1, -2, -3...），
		 * 导致后续释放时即便加了 1，lock 也无法恢复为可用状态（1）。
		 */
		atomic_inc(&gpioled.lock);	/* 恢复 lock 值为 0 */
		return -EBUSY;				/* 返回内核 Busy 错误码，App 层的 open() 将返回失败 */
	}

	/* 成功获得设备使用权，挂载私有数据 */
	filp->private_data = &gpioled; /* 设置私有数据 */
	return 0;
}

/**
 * @description		: 从设备读取数据
 * @param - filp 	: 文件指针
 * @param - buf 	: 用户缓冲区指针
 * @param - cnt 	: 读取的字节数
 * @param - offt 	: 偏移量
 * @return 			: 0 成功
 */
static ssize_t led_read(struct file *filp, char __user *buf, size_t cnt, loff_t *offt)
{
	return 0;
}

/**
 * @description		: 向设备写数据 (控制 LED 状态)
 * @param - filp 	: 文件指针，用于提取私有数据设备结构体
 * @param - buf 	: 用户空间传入的数据缓冲区指针
 * @param - cnt 	: 写入的字节数
 * @param - offt 	: 偏移量
 * @return 			: 0 成功; 负值 失败
 */
static ssize_t led_write(struct file *filp, const char __user *buf, size_t cnt, loff_t *offt)
{
	int retvalue;
	unsigned char databuf[1];
	unsigned char ledstat;
	struct gpioled_dev *dev = filp->private_data; /* 从文件结构体中提取私有数据 */

	/* 从用户空间拷贝控制状态值 */
	retvalue = copy_from_user(databuf, buf, cnt);
	if(retvalue < 0) {
		printk("kernel write failed!\r\n");
		return -EFAULT;
	}

	ledstat = databuf[0];		/* 获取状态值 */

	/* 
	 * 使用标准的 GPIO 子系统接口设置引脚状态：
	 * - 0 代表输出低电平（点亮 LED）
	 * - 1 代表输出高电平（熄灭 LED）
	 */
	if(ledstat == LEDON) {	
		gpio_set_value(dev->led_gpio, 0);	/* 打开LED灯 */
	} else if(ledstat == LEDOFF) {
		gpio_set_value(dev->led_gpio, 1);	/* 关闭LED灯 */
	}
	return 0;
}

/**
 * @description		: 关闭/释放设备，在此处释放锁资源
 * @param - inode 	: inode 指针
 * @param - filp 	: 设备文件指针
 * @return 			: 0 成功
 */
static int led_release(struct inode *inode, struct file *filp)
{
	struct gpioled_dev *dev = filp->private_data;

	/* 
	 * 【锁释放逻辑】
	 * 当占用设备的 App 关闭文件描述符 (close()) 时，
	 * 对原子锁 lock 进行加 1 操作（将其从 0 恢复为 1）。
	 * 此时，其他处于等待状态或后续开启的进程就可以成功打开设备了。
	 */
	atomic_inc(&dev->lock);
	return 0;
}

/* 
 * 字符设备操作函数结构体
 */
static struct file_operations gpioled_fops = {
	.owner = THIS_MODULE,
	.open = led_open,
	.read = led_read,
	.write = led_write,
	.release = 	led_release,
};

/* =========================================================================
 *  【模块加载】驱动入口函数 __init
 * =========================================================================
 */
/**
 * @description	: 驱动入口函数
 * @param 		: 无
 * @return 		: 0 成功; 其他 失败
 */
static int __init led_init(void)
{
	int ret = 0;

	/* 1、初始化原子变量：
	 * 设定初始值为 1，表示当前设备处于空闲状态，允许被打开一次。
	 */
	atomic_set(&gpioled.lock, 1);

	/* ----------------------------------------------------
	 *  第二部分：解析设备树并配置 GPIO
	 * ----------------------------------------------------
	 */
	/* 1、获取设备树节点 */
	gpioled.nd = of_find_node_by_path("/gpioled");
	if(gpioled.nd == NULL) {
		printk("gpioled node not find!\r\n");
		return -EINVAL;
	} else {
		printk("gpioled node find!\r\n");
	}

	/* 2、获取设备树中指定的 gpio 属性，并解析为内核可直接使用的整型 GPIO 编号 */
	gpioled.led_gpio = of_get_named_gpio(gpioled.nd, "led-gpio", 0);
	if(gpioled.led_gpio < 0) {
		printk("can't get led-gpio");
		return -EINVAL;
	}
	printk("led-gpio num = %d\r\n", gpioled.led_gpio);

	/* 3、申请 GPIO 并在驱动中将其配置为输出方向，默认输出高电平（灭灯） 
	 * 本例程直接使用 gpio_direction_output 隐式初始化，在后续标准例程中会加入 gpio_request。
	 */
	ret = gpio_direction_output(gpioled.led_gpio, 1);
	if(ret < 0) {
		printk("can't set gpio!\r\n");
	}

	/* ----------------------------------------------------
	 *  第三部分：注册字符设备与自动创建节点
	 * ----------------------------------------------------
	 */
	/* 1、申请设备号 */
	if (gpioled.major) {		/* 静态分配 */
		gpioled.devid = MKDEV(gpioled.major, 0);
		register_chrdev_region(gpioled.devid, GPIOLED_CNT, GPIOLED_NAME);
	} else {						/* 动态分配 */
		alloc_chrdev_region(&gpioled.devid, 0, GPIOLED_CNT, GPIOLED_NAME);
		gpioled.major = MAJOR(gpioled.devid);
		gpioled.minor = MINOR(gpioled.devid);
	}
	printk("gpioled major=%d,minor=%d\r\n",gpioled.major, gpioled.minor);	
	
	/* 2、初始化 cdev */
	gpioled.cdev.owner = THIS_MODULE;
	cdev_init(&gpioled.cdev, &gpioled_fops);
	
	/* 3、向内核添加 cdev */
	cdev_add(&gpioled.cdev, gpioled.devid, GPIOLED_CNT);

	/* 4、创建设备类 */
	gpioled.class = class_create(THIS_MODULE, GPIOLED_NAME);
	if (IS_ERR(gpioled.class)) {
		return PTR_ERR(gpioled.class);
	}

	/* 5、创建设备 (自动生成 `/dev/gpioled` 节点) */
	gpioled.device = device_create(gpioled.class, NULL, gpioled.devid, NULL, GPIOLED_NAME);
	if (IS_ERR(gpioled.device)) {
		return PTR_ERR(gpioled.device);
	}
	
	return 0;
}

/* =========================================================================
 *  【模块卸载】驱动出口函数 __exit
 * =========================================================================
 */
/**
 * @description	: 驱动出口函数
 * @param 		: 无
 * @return 		: 无
 */
static void __exit led_exit(void)
{
	/* 注销字符设备驱动 */
	cdev_del(&gpioled.cdev);
	unregister_chrdev_region(gpioled.devid, GPIOLED_CNT);

	/* 销毁自动生成的设备及类 */
	device_destroy(gpioled.class, gpioled.devid);
	class_destroy(gpioled.class);
}

/*
 * 入口和出口函数的注册
 */
module_init(led_init);
module_exit(led_exit);

/* 
 * 模块授权与作者信息
 */
MODULE_LICENSE("GPL");
MODULE_AUTHOR("zuozhongkai");
