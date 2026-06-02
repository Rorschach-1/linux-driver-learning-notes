/*
 * ╔═══════════════════════════════════════════════════════════════════════════╗
 * ║         Linux 驱动并发与竞争 —— 基于互斥体（Mutex）的互斥访问例程          ║
 * ║                                                                         ║
 * ║  本文件是 Linux 驱动并发控制的 **第四个例程**（整体第十个例程）。             ║
 * ║  主要解决多应用竞争 LED 的并发问题。在进程上下文中，若需要实现"独占"访问，  ║
 * ║  内核中**最推荐、最常用**的同步原语就是**互斥体（Mutex）**。             ║
 * ╚═══════════════════════════════════════════════════════════════════════════╝
 *
 * ┌──────────────────────────────────────────────────────────────────────┐
 * │           关键概念：互斥体（Mutex）与信号量（Semaphore）的对比             │
 * ├──────────────────────────────────────────────────────────────────────┤
 * │                                                                    │
 * │  【什么是互斥体？】                                                  │
 * │    互斥体是指一次仅允许一个进程使用的同步锁（即二值锁）。其底层也是基于  │
 * │    阻塞休眠机制（当锁不可用时，进程进入睡眠状态让出 CPU）。             │
 * │                                                                    │
 * │  【互斥体与信号量的区别与联系】                                      │
 * │    1. 信号量计数值可以为任意正整数（代表多个可用资源）；而互斥体只能为    │
 * │       0 或 1（专为单资源的“互斥”设计）。                              │
 * │    2. **所有权限制（谁上锁谁解锁）**：                                 │
 * │       - 互斥体要求**必须由加锁的进程来解锁**（必须 A 加锁，A 解锁）。     │
 * │       - 信号量则无此限制，进程 A 可以调用 `down`，进程 B 可以调用 `up`。  │
 * │    3. **递归锁限制**：互斥体不能递归加锁（自己持有锁时不能再次申请）。    │
 * │    4. **效率**：因为互斥体进行了专门的二进制偏向优化，其在大多数情况下的 │
 * │       加解锁速度比通用信号量更快。                                     │
 * │                                                                    │
 * │  【如何选择？】                                                      │
 * │    在进程上下文中，若共享资源数量仅为 1（即纯粹的互斥独占访问），应当    │
 * │    **首选互斥体（Mutex）**而非信号量。                                  │
 * │                                                                    │
 * └──────────────────────────────────────────────────────────────────────┘
 *
 * ┌──────────────────────────────────────────────────────────────────────┐
 * │           互斥体 API 及其在本例程互斥中的应用                           │
 * ├──────────────────────────────────────────────────────────────────────┤
 * │                                                                    │
 * │  【关键 API 说明】                                                  │
 * │    1. struct mutex lock;                 // 声明互斥体结构体         │
 * │    2. mutex_init(&lock);                 // 初始化互斥体             │
 * │    3. mutex_lock_interruptible(&lock);   // 获取（申请）互斥锁       │
 * │       - 作用：如果锁已被占用，调用此函数的进程会进入**可中断睡眠状态**。 │
 * │       - 特点：如果等待期间有 Ctrl+C 等系统信号传来，会被中断并返回非 0 值 │
 * │         （`-ERESTARTSYS`），避免用户程序陷入无法终止的死锁等待。         │
 * │    4. mutex_unlock(&lock);               // 释放互斥锁               │
 * │       - 作用：解锁，并自动唤醒等待队列中在休眠的下一个进程。              │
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
#include <linux/of_gpio.h>  /* 设备树 GPIO 属性解析 API */
#include <linux/semaphore.h>/* 信号量操作头文件 */

#include <asm/mach/map.h>   /* 内存映射 */
#include <asm/uaccess.h>    /* copy_from_user / copy_to_user */
#include <asm/io.h>         /* I/O 读写 API */

/***************************************************************
Copyright © ALIENTEK Co., Ltd. 1998-2029. All rights reserved.
文件名		: mutex.c
作者	  	: 左忠凯
版本	   	: V1.0
描述	   	: 互斥体实验，使用互斥体来实现对实现设备的互斥访问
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
	struct class *class;	/* 设备类 */
	struct device *device;	/* 设备实例 */
	int major;				/* 主设备号 */
	int minor;				/* 次设备号 */
	struct device_node	*nd;/* 设备树中的 LED 设备节点 */
	int led_gpio;			/* LED 对应的 GPIO 编号 */
	struct mutex lock;		/* 互斥体：用作独占锁，控制对整个设备的使用权 */
};

struct gpioled_dev gpioled;	/* 定义全局互斥体保护的 LED 设备 */

/* =========================================================================
 *  【字符设备操作函数】file_operations 成员实现
 * =========================================================================
 */

/**
 * @description		: 打开设备
 * @param - inode 	: 传递给驱动的 inode 指针
 * @param - filp 	: 设备文件指针
 * @return 			: 0 成功; 其他 失败
 */
static int led_open(struct inode *inode, struct file *filp)
{
	filp->private_data = &gpioled; /* 设置私有数据 */

	/* 
	 * 【获取互斥锁（加锁）】
	 * 1. 尝试获取互斥锁。若锁未被占用，直接加锁成功，函数返回 0。
	 * 2. 若锁已被占用，进程会进入休眠状态，直至锁被释放。
	 * 3. 采用 `mutex_lock_interruptible` 保证进程休眠时可以响应系统信号（如 Ctrl+C）。
	 *    - 若等待时收到外部中断信号，函数返回非零值（`-ERESTARTSYS`），驱动程序必须直接返回此值退出。
	 */
	if (mutex_lock_interruptible(&gpioled.lock)) {
		return -ERESTARTSYS; /* 睡眠被外部信号打断，安全退出 */
	}
#if 0
	/* 不可中断获取锁，如果锁被占用，进程将进入不可中断休眠，Ctrl+C 无法退出 */
	mutex_lock(&gpioled.lock);	
#endif

	return 0;
}

/**
 * @description		: 从设备读取数据
 * @param - filp 	: 文件指针
 * @param - buf 	: 用户空间接收缓冲区指针
 * @param - cnt 	: 读取字字节数
 * @param - offt 	: 偏移量
 * @return 			: 0 成功
 */
static ssize_t led_read(struct file *filp, char __user *buf, size_t cnt, loff_t *offt)
{
	return 0;
}

/**
 * @description		: 向设备写数据 (控制 LED 状态)
 * @param - filp 	: 文件指针
 * @param - buf 	: 用户数据缓冲区指针
 * @param - cnt 	: 数据长度
 * @param - offt 	: 偏移量
 * @return 			: 0 成功; 负值 失败
 */
static ssize_t led_write(struct file *filp, const char __user *buf, size_t cnt, loff_t *offt)
{
	int retvalue;
	unsigned char databuf[1];
	unsigned char ledstat;
	struct gpioled_dev *dev = filp->private_data;

	/* 从用户空间拷贝状态数据 */
	retvalue = copy_from_user(databuf, buf, cnt);
	if(retvalue < 0) {
		printk("kernel write failed!\r\n");
		return -EFAULT;
	}

	ledstat = databuf[0];		/* 获取状态值 */

	if(ledstat == LEDON) {	
		gpio_set_value(dev->led_gpio, 0);	/* 打开LED灯 */
	} else if(ledstat == LEDOFF) {
		gpio_set_value(dev->led_gpio, 1);	/* 关闭LED灯 */
	}
	return 0;
}

/**
 * @description		: 关闭/释放设备，在此释放互斥锁
 * @param - inode 	: inode 指针
 * @param - filp 	: 设备文件指针
 * @return 			: 0 成功
 */
static int led_release(struct inode *inode, struct file *filp)
{
	struct gpioled_dev *dev = filp->private_data;

	/* 
	 * 【释放互斥锁（解锁）】
	 * 进程关闭设备文件时，释放互斥锁。
	 * 此时内核会检查是否有进程正在为此互斥锁挂起休眠，
	 * 如果有，则会选择队列中的第一个进程唤醒，让其成功打开设备。
	 */
	mutex_unlock(&dev->lock);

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

	/* 1、初始化互斥体：
	 * 在对其执行任何加解锁操作前，必须进行结构体初始化工作。
	 */
	mutex_init(&gpioled.lock);
	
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

	/* 2、获取设备树中指定的 gpio 属性，并解析为引脚编号 */
	gpioled.led_gpio = of_get_named_gpio(gpioled.nd, "led-gpio", 0);
	if(gpioled.led_gpio < 0) {
		printk("can't get led-gpio");
		return -EINVAL;
	}
	printk("led-gpio num = %d\r\n", gpioled.led_gpio);

	/* 3、配置 GPIO 输出方向，默认输出高电平（灭灯） */
	ret = gpio_direction_output(gpioled.led_gpio, 1);
	if(ret < 0) {
		printk("can't set gpio!\r\n");
	}

	/* ----------------------------------------------------
	 *  第三部分：注册字符设备与自动创建节点
	 * ----------------------------------------------------
	 */
	/* 1、创建设备号 */
	if (gpioled.major) {		/*  定义了设备号 */
		gpioled.devid = MKDEV(gpioled.major, 0);
		register_chrdev_region(gpioled.devid, GPIOLED_CNT, GPIOLED_NAME);
	} else {						/* 没有定义设备号 */
		alloc_chrdev_region(&gpioled.devid, 0, GPIOLED_CNT, GPIOLED_NAME);	/* 申请设备号 */
		gpioled.major = MAJOR(gpioled.devid);	/* 获取分配的主设备号 */
		gpioled.minor = MINOR(gpioled.devid);	/* 获取分配的次设备号 */
	}
	printk("gpioled major=%d,minor=%d\r\n",gpioled.major, gpioled.minor);	
	
	/* 2、初始化 cdev */
	gpioled.cdev.owner = THIS_MODULE;
	cdev_init(&gpioled.cdev, &gpioled_fops);
	
	/* 3、添加一个 cdev */
	cdev_add(&gpioled.cdev, gpioled.devid, GPIOLED_CNT);

	/* 4、创建类 */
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

	/* 销毁设备节点和类 */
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
