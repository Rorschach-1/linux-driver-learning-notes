/*
 * ╔═══════════════════════════════════════════════════════════════════════════╗
 * ║         Linux 驱动并发与竞争 —— 基于自旋锁（Spinlock）的互斥访问例程          ║
 * ║                                                                         ║
 * ║  本文件是 Linux 驱动并发控制的 **第二个例程**（整体第八个例程）。             ║
 * ║  同样用于解决多应用竞争 LED 的并发问题。相比上一个原子操作（atomic）例程，║
 * ║  本例通过**自旋锁（spinlock_t）**加状态标志位保护临界区，实现互斥。       ║
 * ╚═══════════════════════════════════════════════════════════════════════════╝
 *
 * ┌──────────────────────────────────────────────────────────────────────┐
 * │           关键概念：自旋锁（Spinlock）与临界区保护                        │
 * ├──────────────────────────────────────────────────────────────────────┤
 * │                                                                    │
 * │  【什么是自旋锁？】                                                  │
 * │    自旋锁是 Linux 内核中最常用的锁机制之一。当一个执行流试图获取已被他人   │
 * │    占用的锁时，它不会进入睡眠，而是在原地不断循环、"自旋"（即忙等待），   │
 * │    直到持有锁者释放。                                                 │
 * │                                                                    │
 * │  【自旋锁的特点与限制（极其重要）】                                    │
 * │    1. 自旋锁适用于保护**执行时间极短**的临界区。                         │
 * │    2. 自旋锁持有期间**绝对不能进入睡眠或让出 CPU**！例如：                 │
 * │       在锁内不能调用 `msleep`、`copy_from_user`、`copy_to_user`、       │
 * │       `kmalloc` 或进行可能引发页面调入的内存访问操作，否则会引起系统死锁。│
 * │    3. 自旋锁可以在中断上下文中使用（而信号量/互斥体不行，因为中断不能睡眠）。│
 * │                                                                    │
 * └──────────────────────────────────────────────────────────────────────┘
 *
 * ┌──────────────────────────────────────────────────────────────────────┐
 * │           自旋锁 API 与本例程中的调用流程（保存/恢复中断状态）             │
 * ├──────────────────────────────────────────────────────────────────────┤
 * │                                                                    │
 * │  【关键 API 说明】                                                  │
 * │    1. spinlock_t lock;                   // 声明自旋锁变量           │
 * │    2. spin_lock_init(&lock);             // 初始化自旋锁             │
 * │    3. spin_lock_irqsave(&lock, flags);   // 上锁（最安全的方式）     │
 * │       - 作用：禁止本地 CPU 中断，将当前中断状态保存到 flags 变量中，然后 │
 * │         获取自旋锁。防止中断处理程序中发生竞争。                       │
 * │    4. spin_unlock_irqrestore(&lock, flags); // 解锁                   │
 * │       - 作用：释放锁，并恢复之前保存在 flags 中的中断状态。             │
 * │                                                                    │
 * │  【本驱动中的设计方案】                                              │
 * │    ● 临界区资源：`gpioled.dev_stats` （标志设备是否被打开的共享变量）     │
 * │    ● 保护逻辑：                                                      │
 * │      - 多个应用同时调用 `open` 时，对 `dev_stats` 的读写判断属于竞争条件。│
 * │      - 我们使用自旋锁包围这部分读写逻辑。                             │
 * │      - 注意：自旋锁**只保护对 `dev_stats` 读写这极短的一瞬间**。在整个 25秒 │
 * │        的应用占用期内，自旋锁早已释放！真正起拦截作用的是 `dev_stats` 变量。│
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

#include <asm/mach/map.h>   /* 内存映射 */
#include <asm/uaccess.h>    /* copy_from_user / copy_to_user */
#include <asm/io.h>         /* I/O 读写 API */

/***************************************************************
Copyright © ALIENTEK Co., Ltd. 1998-2029. All rights reserved.
文件名		: spinlock.c
作者	  	: 左忠凯
版本	   	: V1.0
描述	   	: 自旋锁实验，使用自旋锁来实现对实现设备的互斥访问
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
	int led_gpio;			/* LED 对应的 GPIO 编号 */
	int dev_stats;			/* 设备使用状态：0代表空闲未使用；>0(通常是1)代表已被占用 */
	spinlock_t lock;		/* 自旋锁：用来保护共享变量 dev_stats */
};

struct gpioled_dev gpioled;	/* 定义全局自旋锁保护的 LED 设备 */

/* =========================================================================
 *  【字符设备操作函数】file_operations 成员实现
 * =========================================================================
 */

/**
 * @description		: 打开设备
 * @param - inode 	: 传递给驱动的 inode 指针
 * @param - filp 	: 设备文件指针
 * @return 			: 0 成功; -EBUSY 设备已被占用，打开失败
 */
static int led_open(struct inode *inode, struct file *filp)
{
	unsigned long flags;
	filp->private_data = &gpioled; /* 设置私有数据 */

	/* 
	 * 【临界区上锁】
	 * 1. 禁用本地 CPU 中断并保存当前中断标志到 flags。
	 * 2. 获取自旋锁 gpioled.lock。
	 *    此时对 gpioled.dev_stats 的读写受到严格保护，防止其它 CPU 核或中断服务程序同时修改。
	 */
	spin_lock_irqsave(&gpioled.lock, flags);	/* 上锁 */
	
	if (gpioled.dev_stats) {					/* 如果标志位不为 0，说明设备已被其他 App 占用 */
		/* 
		 * 必须先解锁释放，并恢复中断状态，然后再返回错误码！
		 * 否则锁会被一直占用，导致整个系统后续出现死锁。
		 */
		spin_unlock_irqrestore(&gpioled.lock, flags);/* 解锁 */
		return -EBUSY;                           /* 返回忙碌错误 */
	}
	
	gpioled.dev_stats++;	/* 标记设备已被使用 (0 -> 1) */
	
	/*
	 * 【临界区解锁】
	 * 离开临界区，必须立即释放锁，并使能中断，让出 CPU 执行权限。
	 * 保证锁的持有时间尽可能短。
	 */
	spin_unlock_irqrestore(&gpioled.lock, flags);/* 解锁 */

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
		gpio_set_value(dev->led_gpio, 0);	/* 打开LED灯 (输出低电平) */
	} else if(ledstat == LEDOFF) {
		gpio_set_value(dev->led_gpio, 1);	/* 关闭LED灯 (输出高电平) */
	}
	return 0;
}

/**
 * @description		: 关闭/释放设备，在此重置占用标志位
 * @param - inode 	: inode 指针
 * @param - filp 	: 设备文件指针
 * @return 			: 0 成功
 */
static int led_release(struct inode *inode, struct file *filp)
{
	unsigned long flags;
	struct gpioled_dev *dev = filp->private_data;

	/* 
	 * 【临界区保护】
	 * 修改 dev_stats 同样是写操作，需要自旋锁保护。
	 */
	spin_lock_irqsave(&dev->lock, flags);	/* 上锁 */
	if (dev->dev_stats) {
		dev->dev_stats--;                   /* 标记设备已被释放 (1 -> 0) */
	}
	spin_unlock_irqrestore(&dev->lock, flags);/* 解锁 */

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

	/* 1、初始化自旋锁：
	 * 在使用自旋锁进行任何上锁操作前，必须调用此函数进行锁内部状态的配置。
	 */
	spin_lock_init(&gpioled.lock);
	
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
