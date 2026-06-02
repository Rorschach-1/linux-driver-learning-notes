/*
 * ╔═══════════════════════════════════════════════════════════════════════════╗
 * ║         Linux 驱动并发与竞争 —— 基于信号量（Semaphore）的互斥访问例程         ║
 * ║                                                                         ║
 * ║  本文件是 Linux 驱动并发控制的 **第三个例程**（整体第九个例程）。             ║
 * ║  同样用于解决多应用竞争 LED 的并发问题。相比自旋锁，本例采用**信号量**    ║
 * ║  （semaphore）来实现设备的独占访问。                                    ║
 * ╚═══════════════════════════════════════════════════════════════════════════╝
 *
 * ┌──────────────────────────────────────────────────────────────────────┐
 * │           关键概念：信号量（Semaphore）与自旋锁的深度对比                 │
 * ├──────────────────────────────────────────────────────────────────────┤
 * │                                                                    │
 * │  【什么是信号量？】                                                  │
 * │    信号量是用于保护临界区资源的一种同步机制。它维护一个计数值（表示可用  │
 * │    资源的数量）。当进程试图获取信号量且其值为 0 时，该进程不会自旋，    │
 * │    而是会**进入休眠状态**（让出 CPU，挂载到信号量等待队列中），直到持有  │
 * │    信号量的执行流释放锁并将其唤醒。                                   │
 * │                                                                    │
 * │  【信号量与自旋锁的区别】                                            │
 * │    - **睡眠特性**：信号量允许睡眠/阻塞，自旋锁不允许睡眠（只能自旋）。 │
 * │    - **中断上下文**：信号量只能在**进程上下文**中使用（因为中断处理函数 │
 * │      不能睡眠，所以中断中不能获取信号量）。自旋锁可以在中断中使用。    │
 * │    - **临界区执行时间**：临界区执行时间较长（或包含睡眠/阻塞操作）时用  │
 * │      信号量；临界区非常短（几微秒、几纳秒）时用自旋锁。                │
 * │                                                                    │
 * └──────────────────────────────────────────────────────────────────────┘
 *
 * ┌──────────────────────────────────────────────────────────────────────┐
 * │           信号量 API 及在本例互斥中的应用（为什么可以睡眠？）           │
 * ├──────────────────────────────────────────────────────────────────────┤
 * │                                                                    │
 * │  【关键 API 说明】                                                  │
 * │    1. struct semaphore sem;               // 声明信号量结构体         │
 * │    2. sema_init(&sem, 1);                 // 初始化信号量计数值为 1    │
 * │       - 初始值为 1 的信号量被称为**二值信号量**，效果等同于互斥锁。      │
 * │    3. down_interruptible(&sem);           // 获取（申请）信号量       │
 * │       - 如果信号量为 0，调用该函数的进程将进入可中断睡眠状态。          │
 * │       - "可中断"：如果等待期间有系统信号（如 Ctrl+C 信号）传来，休眠会被 │
 * │         打断并返回非 0 值（`-ERESTARTSYS`）。这能提供更好的用户体验。   │
 * │    4. up(&sem);                           // 释放信号量               │
 * │       - 将信号量计数值加 1，并唤醒在等待队列中休眠的其他进程。           │
 * │                                                                    │
 * │  【本驱动中的互斥机制设计】                                          │
 * │    ● 在 `led_open` 中直接调用 `down_interruptible(&gpioled.sem)`：  │
 * │      - 初始值为 1。App A 第一个 open，直接拿走信号量（计数 1 -> 0）。   │
 * │      - App B 第二个 open 时，信号量为 0，App B 进程直接在 open 处休眠。 │
 * │      - 注意：因为信号量允许睡眠，我们**无需设置全局 dev_stats 变量**！    │
 * │        因为信号量本身的值就是设备占用的标志，且可以直接拦截并休眠进程。  │
 * │    ● 在 `led_release` (即 close()) 中调用 `up(&dev->sem)`：         │
 * │      - 释放信号量（计数 0 -> 1），如果 App B 在休眠等待，它将被自动唤醒  │
 * │        并成功打开设备。                                               │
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
#include <linux/semaphore.h>/* 信号量操作的核心头文件，声明了 sema_init/down/up 等 */

#include <asm/mach/map.h>   /* 内存映射 */
#include <asm/uaccess.h>    /* copy_from_user / copy_to_user */
#include <asm/io.h>         /* I/O 读写 API */

/***************************************************************
Copyright © ALIENTEK Co., Ltd. 1998-2029. All rights reserved.
文件名		: semaphore.c
作者	  	: 左忠凯
版本	   	: V1.0
描述	   	: 信号量实验，使用信号量来实现对实现设备的互斥访问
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
	struct semaphore sem;	/* 信号量：用作互斥锁，控制对整个设备的使用权 */
};

struct gpioled_dev gpioled;	/* 定义全局信号量保护的 LED 设备 */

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
	 * 【获取信号量（加锁）】
	 * 1. 尝试获取信号量。若信号量值 > 0，计数值减 1，函数返回 0，成功打开设备。
	 * 2. 若信号量值为 0，则当前进程会进入休眠状态，直到其它进程释放信号量。
	 * 3. 使用 `down_interruptible` 使得进程在等待期间可以被信号（如 Ctrl+C）打断。
	 *    - 如果等待期间被打断，函数返回非零值（`-ERESTARTSYS`），驱动将其向上返回，
	 *      内核会让应用层重新启动该系统调用或安全退出。
	 */
	if (down_interruptible(&gpioled.sem)) { 
		return -ERESTARTSYS; /* 可中断睡眠被信号打断，返回系统调用重启错误码 */
	}
#if 0
	/* 传统 down API，如果信号量为0，进程进入不可中断睡眠状态，Ctrl+C 无法终止进程 */
	down(&gpioled.sem);		
#endif

	return 0;
}

/**
 * @description		: 从设备读取数据
 * @param - filp 	: 文件指针
 * @param - buf 	: 用户缓冲区指针
 * @param - cnt 	: 读取数据长度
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
 * @description		: 关闭/释放设备，在此释放信号量以唤醒后续进程
 * @param - inode 	: inode 指针
 * @param - filp 	: 设备文件指针
 * @return 			: 0 成功
 */
static int led_release(struct inode *inode, struct file *filp)
{
	struct gpioled_dev *dev = filp->private_data;

	/* 
	 * 【释放信号量（解锁）】
	 * 进程关闭设备文件时，释放信号量（计数值从 0 加回 1）。
	 * 如果有其他进程在 `led_open` 中处于挂起休眠状态，它将被自动唤醒，
	 * 随后获取信号量并成功打开设备。
	 */
	up(&dev->sem);		/* 释放信号量，信号量值加 1 */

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

	/* 1、初始化信号量：
	 * 计数值初始化为 1，代表当前有 1 个可用资源，也就是只允许 1 个进程打开。
	 */
	sema_init(&gpioled.sem, 1);
	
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
