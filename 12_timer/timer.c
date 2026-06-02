/*
 * ╔═══════════════════════════════════════════════════════════════════════════╗
 * ║            Linux 内核定时器（Timer）与 ioctl 控制型字符设备驱动             ║
 * ║                                                                         ║
 * ║  本文件是 Linux 驱动学习的 **第十二个例程**。                              ║
 * ║  主要讲解 Linux 内核软件定时器的使用，并首次引入字符设备的 **ioctl**       ║
 * ║  控制接口（取代普通的 read/write 读写），实现周期性闪烁 LED 的控制。      ║
 * ╚═══════════════════════════════════════════════════════════════════════════╝
 *
 * ┌──────────────────────────────────────────────────────────────────────┐
 * │           关键概念：内核定时器（Software Timer）与 jiffies                │
 * ├──────────────────────────────────────────────────────────────────────┤
 * │                                                                    │
 * │  【内核定时器原理】                                                  │
 * │    Linux 内核定时器是基于系统节拍率（HZ）的**软件定时器**。一旦定时时间  │
 * │    到期，指定的定时器回调函数就会被执行。其并不是硬件定时器。            │
 * │                                                                    │
 * │  【jiffies 与 HZ】                                                   │
 * │    - **jiffies**：系统自启动以来的时钟滴答数，为内核全局无符号长整型变量。│
 * │    - **HZ**：系统节拍率（一秒内产生的时钟中断次数）。IMX6ULL 常配置为100。 │
 * │    - **时间计算**：目标节拍数 = 当前节拍数(jiffies) + 延迟节拍数。         │
 * │      例如：延迟 1 秒表示为 `jiffies + HZ`；                                │
 * │            延迟 ms 毫秒表示为 `jiffies + msecs_to_jiffies(ms)`。          │
 * │                                                                    │
 * │  【内核定时器的局限与安全原则（极其重要）】                           │
 * │    定时器到期回调函数是在**中断上下文（软中断 context）**中执行的！        │
 * │    因此，回调函数中：                                                │
 * │    - **绝对不能调用任何可能引起休眠或阻塞的函数**（如 `msleep`、         │
 * │      `copy_from_user`、信号量等）。                                  │
 * │    - 保护共享变量必须使用自旋锁（Spinlock），绝不能用信号量/互斥体。    │
 * │                                                                    │
 * └──────────────────────────────────────────────────────────────────────┘
 *
 * ┌──────────────────────────────────────────────────────────────────────┐
 * │           ioctl 接口与 unlocked_ioctl                                │
 * ├──────────────────────────────────────────────────────────────────────┤
 * │                                                                    │
 * │  【为什么引入 ioctl？】                                               │
 * │    对于有些设备（如定时器开关、波特率设置、设备重启），我们并不是在发送/  │
 * │    接收流数据（read/write），而是下发一些**控制指令**。ioctl（Input/     │
 * │    Output Control）就是专门为此而生的控制型接口。                      │
 * │                                                                    │
 * │  【unlocked_ioctl】                                                  │
 * │    现代 Linux 内核使用 `.unlocked_ioctl` 关联 file_operations，取代了   │
 * │    旧版本中需要持有大内核锁（BKL）的 `.ioctl`。其不需要内核锁定，效率更高。│
 * │                                                                    │
 * │  【ioctl 命令定义规则】                                               │
 * │    为了防止命令冲突，Linux 使用专用宏来组合生成唯一的 ioctl 命令号：      │
 * │      `_IO(type, nr)`     : 无数据传递的控制指令。                     │
 * │      `_IOR(type, nr, sz)`: 从驱动读取数据到用户空间。                 │
 * │      `_IOW(type, nr, sz)`: 从用户空间写入数据到驱动。                 │
 * │    本例定义：0XEF 为魔数 (type)，命令序号 (nr) 分别为 1, 2, 3。          │
 * │                                                                    │
 * └──────────────────────────────────────────────────────────────────────┘
 */

/* =========================================================================
 *  【准备工作 A】头文件包含
 * =========================================================================
 */
#include <linux/types.h>    /* 基本数据类型定义 */
#include <linux/kernel.h>   /* printk() */
#include <linux/delay.h>    /* 延时 */
#include <linux/ide.h>      /* copy_from_user 等 */
#include <linux/init.h>     /* __init / __exit */
#include <linux/module.h>   /* 模块授权 */
#include <linux/errno.h>    /* 错误码 */
#include <linux/gpio.h>     /* GPIO 子系统 API */
#include <linux/cdev.h>     /* cdev 字符设备 */
#include <linux/device.h>   /* 自动建节点 */
#include <linux/of.h>       /* 设备树 API */
#include <linux/of_address.h>/* 设备树地址映射 */
#include <linux/of_gpio.h>  /* 设备树 GPIO */
#include <linux/semaphore.h>/* 信号量 */
#include <linux/timer.h>    /* 内核定时器核心头文件，声明了 init_timer/add_timer 等 */

#include <asm/mach/map.h>   /* 内存映射 */
#include <asm/uaccess.h>    /* 空间拷贝 */
#include <asm/io.h>         /* I/O 读写 */

/***************************************************************
Copyright © ALIENTEK Co., Ltd. 1998-2029. All rights reserved.
文件名		: timer.c
作者	  	: 左忠凯
版本	   	: V1.0
描述	   	: Linux内核定时器实验
其他	   	: 无
论坛 	   	: www.openedv.com
日志	   	: 初版V1.0 2019/7/24 左忠凯创建
***************************************************************/

/* =========================================================================
 *  【准备工作 B】宏定义与常量
 * =========================================================================
 */
#define TIMER_CNT		1		/* 申请设备号个数 */
#define TIMER_NAME		"timer"	/* 设备节点名称 (/dev/timer) */

/* 
 * 【利用 _IO 宏定义 ioctl 控制命令】
 * 第一个参数 0XEF 代表魔数（通常为一个自定义字符/十六进制数，用以区分驱动类型）
 * 第二个参数 0x1/2/3 代表具体的命令序号
 */
#define CLOSE_CMD 		(_IO(0XEF, 0x1))	/* 关闭定时器命令 */
#define OPEN_CMD		(_IO(0XEF, 0x2))	/* 打开/启动定时器命令 */
#define SETPERIOD_CMD	(_IO(0XEF, 0x3))	/* 修改定时器周期命令 */

#define LEDON 			1		/* 开灯电平状态（设备树 GPIO 子系统取反控制） */
#define LEDOFF 			0		/* 关灯电平状态 */

/* =========================================================================
 *  【核心结构】自定义设备结构体
 * =========================================================================
 */
struct timer_dev{
	dev_t devid;			/* 设备号 (32位) */
	struct cdev cdev;		/* 字符设备结构 */
	struct class *class;	/* 设备类 */
	struct device *device;	/* 设备实例 */
	int major;				/* 主设备号 */
	int minor;				/* 次设备号 */
	struct device_node	*nd;/* 设备树中的 LED 节点 */
	int led_gpio;			/* LED 使用的 GPIO 编号 */
	int timeperiod; 		/* 定时器定时周期，单位为 ms */
	struct timer_list timer;/* 定义 Linux 内核定时器结构体 */
	spinlock_t lock;		/* 自旋锁：用来保护多执行流共享的 timeperiod 变量 */
};

struct timer_dev timerdev;	/* 全局定时器控制的 LED 设备 */

/* =========================================================================
 *  【硬件配置】配置 LED 相关的 GPIO 属性
 * =========================================================================
 */
/**
 * @description	: 初始化LED灯IO
 * @param 		: 无
 * @return 		: 0 成功; 负值 失败
 */
static int led_init(void)
{
	int ret = 0;

	/* 1、在设备树中寻找 "/gpioled" 节点 */
	timerdev.nd = of_find_node_by_path("/gpioled");
	if (timerdev.nd == NULL) {
		return -EINVAL;
	}

	/* 2、获取指定的 GPIO 引脚编号 */
	timerdev.led_gpio = of_get_named_gpio(timerdev.nd ,"led-gpio", 0);
	if (timerdev.led_gpio < 0) {
		printk("can't get led\r\n");
		return -EINVAL;
	}
	
	/* 3、申请 GPIO 并将其设置为输出方向，默认输出高电平（灭灯） */
	gpio_request(timerdev.led_gpio, "led");		
	ret = gpio_direction_output(timerdev.led_gpio, 1);
	if(ret < 0) {
		printk("can't set gpio!\r\n");
	}
	return 0;
}

/* =========================================================================
 *  【字符设备操作函数】file_operations 成员实现
 * =========================================================================
 */

/**
 * @description		: 打开设备
 */
static int timer_open(struct inode *inode, struct file *filp)
{
	int ret = 0;
	filp->private_data = &timerdev;	/* 挂载私有数据 */

	timerdev.timeperiod = 1000;		/* 设定默认的闪烁周期为 1000ms (1秒) */
	ret = led_init();				/* 初始化 LED GPIO */
	if (ret < 0) {
		return ret;
	}

	return 0;
}

/**
 * @description		: ioctl 控制回调函数，处理控制命令
 * @param - filp 	: 文件描述符指针
 * @param - cmd 	: 应用程序发送过来的命令号 (CLOSE_CMD, OPEN_CMD 等)
 * @param - arg 	: 用户下发的参数（可以代表数值，亦可以代表用户空间内存指针）
 * @return 			: 0 成功; 其他 失败
 */
static long timer_unlocked_ioctl(struct file *filp, unsigned int cmd, unsigned long arg)
{
	struct timer_dev *dev =  (struct timer_dev *)filp->private_data;
	int timerperiod;
	unsigned long flags;
	
	switch (cmd) {
		case CLOSE_CMD:		/* 1. 关闭定时器 */
			/* del_timer_sync 会同步等待可能正在运行的定时器回调函数执行完毕，
			 * 在多核 SMP 系统中可有效防范竞态竞争。
			 */
			del_timer_sync(&dev->timer);
			break;
			
		case OPEN_CMD:		/* 2. 开启定时器 */
			/* 
			 * 从共享内存读取 timeperiod 变量值。因该值也会在定时器中断中读取，
			 * 需要使用自旋锁进行保护。
			 */
			spin_lock_irqsave(&dev->lock, flags);
			timerperiod = dev->timeperiod;
			spin_unlock_irqrestore(&dev->lock, flags);
			
			/*
			 * mod_timer 激活/修改定时器到期时间：
			 * 设定到期时间为：当前时间 (jiffies) + 设定的时钟滴答数。
			 */
			mod_timer(&dev->timer, jiffies + msecs_to_jiffies(timerperiod));
			break;
			
		case SETPERIOD_CMD: /* 3. 修改定时器周期 */
			/* 获取锁并修改定时周期数值 */
			spin_lock_irqsave(&dev->lock, flags);
			dev->timeperiod = arg; /* 此时参数 arg 即为用户传入的毫秒时间值 */
			spin_unlock_irqrestore(&dev->lock, flags);
			
			/* 重新设置/重激活定时器 */
			mod_timer(&dev->timer, jiffies + msecs_to_jiffies(arg));
			break;
			
		default:
			break;
	}
	return 0;
}

/* 
 * 字符设备操作接口绑定
 */
static struct file_operations timer_fops = {
	.owner = THIS_MODULE,
	.open = timer_open,
	.unlocked_ioctl = timer_unlocked_ioctl, /* 注册控制接口 ioctl */
};

/* =========================================================================
 *  【定时器回调函数】到期执行的软中断函数
 * =========================================================================
 */
/**
 * @description     : 定时器中断服务函数
 * @param - arg     : 注册定时器时挂载的用户指针数据（强转为 unsigned long）
 * @return          : 无
 */
void timer_function(unsigned long arg)
{
	struct timer_dev *dev = (struct timer_dev *)arg; /* 取回设备结构体指针 */
	static int sta = 1;
	int timerperiod;
	unsigned long flags;

	/* 1. 翻转 LED 的电平状态 */
	sta = !sta;		
	gpio_set_value(dev->led_gpio, sta);
	
	/* 
	 * 2. 【重新激活定时器】实现循环周期闪烁
	 * 定时器是单次生效的，当到期后它的使命就结束了。
	 * 为了实现连续闪烁，必须在回调函数内部，获取最新的时间周期，
	 * 然后调用 mod_timer 再次往后预定时间，实现不间断地“接力”。
	 */
	spin_lock_irqsave(&dev->lock, flags);
	timerperiod = dev->timeperiod; /* 自旋锁保护下读取最新的周期 */
	spin_unlock_irqrestore(&dev->lock, flags);
	
	/* 重新触发下一次定时 */
	mod_timer(&dev->timer, jiffies + msecs_to_jiffies(timerperiod)); 
}

/* =========================================================================
 *  【模块加载】驱动入口函数 __init
 * =========================================================================
 */
/**
 * @description	: 驱动入口函数
 * @param 		: 无
 * @return 		: 0 成功; 其他 失败
 */
static int __init timer_init(void)
{
	/* 初始化自旋锁 */
	spin_lock_init(&timerdev.lock);

	/* ----------------------------------------------------
	 *  第一部分：注册字符设备与自动创建节点
	 * ----------------------------------------------------
	 */
	/* 1、创建设备号 */
	if (timerdev.major) {		
		timerdev.devid = MKDEV(timerdev.major, 0);
		register_chrdev_region(timerdev.devid, TIMER_CNT, TIMER_NAME);
	} else {						
		alloc_chrdev_region(&timerdev.devid, 0, TIMER_CNT, TIMER_NAME);	
		timerdev.major = MAJOR(timerdev.devid);	
		timerdev.minor = MINOR(timerdev.devid);	
	}
	
	/* 2、初始化 cdev */
	timerdev.cdev.owner = THIS_MODULE;
	cdev_init(&timerdev.cdev, &timer_fops);
	
	/* 3、注册 cdev */
	cdev_add(&timerdev.cdev, timerdev.devid, TIMER_CNT);

	/* 4、自动创建类 */
	timerdev.class = class_create(THIS_MODULE, TIMER_NAME);
	if (IS_ERR(timerdev.class)) {
		return PTR_ERR(timerdev.class);
	}

	/* 5、自动创建设备 (生成 `/dev/timer` 节点) */
	timerdev.device = device_create(timerdev.class, NULL, timerdev.devid, NULL, TIMER_NAME);
	if (IS_ERR(timerdev.device)) {
		return PTR_ERR(timerdev.device);
	}
	
	/* ----------------------------------------------------
	 *  第二部分：软件定时器初始化配置
	 * ----------------------------------------------------
	 */
	/* 6、配置定时器结构体属性
	 * init_timer 会清除定时器的一些内核内部标志。
	 * 随后指定定时器触发时的回调函数及需要传递的参数。
	 * 注意：此时定时器并没有被激活启动（因为没有指定expires，也未调用add_timer/mod_timer）。
	 */
	init_timer(&timerdev.timer);
	timerdev.timer.function = timer_function;         /* 绑定到期回调函数 */
	timerdev.timer.data = (unsigned long)&timerdev;  /* 绑定入参，传回设备结构体 */
	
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
static void __exit timer_exit(void)
{
	/* 1、卸载时强制关闭 LED (引脚拉高) */
	gpio_set_value(timerdev.led_gpio, 1);	
	
	/* 
	 * 2、同步关闭定时器 
	 * 必须在卸载驱动时强行把定时器从内核链表移出，防止驱动代码已经卸载，
	 * 而内核定时器还在到期触发回调，从而引发内核崩溃（Oops）。
	 */
	del_timer_sync(&timerdev.timer);		
#if 0
	/* 异步删除定时器，不保证等待多核运行完毕，一般在要求不严格的卸载中使用 */
	del_timer(&timerdev.timer);
#endif

	/* 3、释放 GPIO 引脚资源 */
	gpio_free(timerdev.led_gpio);		
	
	/* 4、注销字符设备驱动 */
	cdev_del(&timerdev.cdev);
	unregister_chrdev_region(timerdev.devid, TIMER_CNT); 

	/* 5、销毁类与实例 */
	device_destroy(timerdev.class, timerdev.devid);
	class_destroy(timerdev.class);
}

/*
 * 入口与出口注册
 */
module_init(timer_init);
module_exit(timer_exit);

/* 
 * 模块信息
 */
MODULE_LICENSE("GPL");
MODULE_AUTHOR("zuozhongkai");
