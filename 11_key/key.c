/*
 * ╔═══════════════════════════════════════════════════════════════════════════╗
 * ║                 Linux 输入型字符设备驱动 —— 按键输入检测                    ║
 * ║                                                                         ║
 * ║  本文件是 Linux 驱动学习的 **第十一个例程**。                              ║
 * ║  相比前几个控制/输出型驱动（控制 LED、BEEP 等），本例程是首个**输入型**     ║
 * ║  设备驱动 —— 通过读取 GPIO 的输入电平来检测按键的按下与释放状态。         ║
 * ╚═══════════════════════════════════════════════════════════════════════════╝
 *
 * ┌──────────────────────────────────────────────────────────────────────┐
 * │           按键硬件原理与输入引脚检测                                     │
 * ├──────────────────────────────────────────────────────────────────────┤
 * │                                                                    │
 * │  正点原子阿尔法开发板 KEY0 的电路连接：                                │
 * │                                                                    │
 * │    IMX6ULL SoC                      GND                            │
 * │    ┌──────────┐                      ▲                             │
 * │    │          │      GPIO1_IO18      │                             │
 * │    │   GPIO1  │─────────────────── 按键KEY0                        │
 * │    │   IO18   │                                                    │
 * │    └──────────┘                                                    │
 * │                                                                    │
 * │  - 默认状态：引脚通过内部/外部上拉电阻保持 **高电平（1）**。             │
 * │  - 按键按下：电路接通 GND，引脚被下拉为 **低电平（0）**。                │
 * │  - 按键释放：引脚重新恢复为 **高电平（1）**。                            │
 * │                                                                    │
 * └──────────────────────────────────────────────────────────────────────┘
 *
 * ┌──────────────────────────────────────────────────────────────────────┐
 * │           本例核心新知识点：GPIO 申请与读取 API                          │
 * ├──────────────────────────────────────────────────────────────────────┤
 * │                                                                    │
 * │  1. gpio_request(gpio, label)：【引脚独占申请】                       │
 * │     - 作用：向内核申请使用某个 GPIO。如果返回 0 则表示申请成功。         │
 * │     - 意义：类似于内存申请，防止其它驱动同时操作同一个引脚造成冲突。     │
 * │                                                                    │
 * 2. gpio_free(gpio)：                                                 │
 * │     - 作用：释放之前申请的 GPIO 引脚。通常在驱动卸载时调用。           │
 * │                                                                    │
 * │  3. gpio_direction_input(gpio)：                                     │
 * │     - 作用：配置指定的 GPIO 引脚为 **输入模式**，用于读取电平。        │
 * │                                                                    │
 * │  4. gpio_get_value(gpio)：                                           │
 * │     - 作用：读取该 GPIO 引脚的当前逻辑电平。返回 0 (低电平) 或 1 (高电平)│
 * │                                                                    │
 * └──────────────────────────────────────────────────────────────────────┘
 *
 * ┌──────────────────────────────────────────────────────────────────────┐
 * │           本驱动设计局限性与思考（进阶驱动的铺垫）                        │
 * ├──────────────────────────────────────────────────────────────────────┤
 * │                                                                    │
 * │  【局限一：忙等待（Busy Waiting）阻塞 CPU】                           │
 * │    在 `key_read` 中，若检测到按键按下，驱动会通过一个死循环             │
 * │    `while(!gpio_get_value(...))` 等待按键释放。在这期间，当前 CPU      │
 * │    核心会被完全卡死，无法处理其它进程，造成严重的 CPU 资源浪费。        │
 * │    *解决方案*：后续会学习**中断（IRQ）**与**等待队列（Wait Queue）**，   │
 * │    实现非阻塞式睡眠等待。                                             │
 * │                                                                    │
 * │  【局限二：没有机械消抖（Debouncing）】                                │
 * │    机械按键按下和释放的瞬间会产生几毫秒的金属弹片接触抖动（噪声）。      │
 * │    本例中未做任何消抖处理，在复杂业务中可能会产生多次触发误差。          │
 * │    *解决方案*：后续会引入**内核定时器（Timer）**做延时消抖。              │
 * │                                                                    │
 * │  【局限三：轮询式读取】                                              │
 * │    App 端不得不通过一个死循环 `while(1) read(...)` 疯狂读取状态。      │
 * │    *解决方案*：后续会使用 Linux 标准的 **Input 子系统** 自动上报事件。   │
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
#include <linux/module.h>   /* 模块信息声明 */
#include <linux/errno.h>    /* 错误码 */
#include <linux/gpio.h>     /* 标准 GPIO 子系统头文件，包含 gpio_request/free 等 */
#include <linux/cdev.h>     /* cdev 字符设备结构及 API */
#include <linux/device.h>   /* 自动建节点 API */
#include <linux/of.h>       /* 设备树 API */
#include <linux/of_address.h>/* 设备树内存映射 API */
#include <linux/of_gpio.h>  /* 设备树 GPIO 属性获取 API */
#include <linux/semaphore.h>/* 信号量定义 */

#include <asm/mach/map.h>   /* 内存映射 */
#include <asm/uaccess.h>    /* copy_to_user 内存拷贝 API */
#include <asm/io.h>         /* I/O 读写 API */

/***************************************************************
Copyright © ALIENTEK Co., Ltd. 1998-2029. All rights reserved.
文件名		: key.c
作者	  	: 左忠凯
版本	   	: V1.0
描述	   	: Linux按键输入驱动实验
其他	   	: 无
论坛 	   	: www.openedv.com
日志	   	: 初版V1.0 2019/7/18 左忠凯创建
***************************************************************/

/* =========================================================================
 *  【准备工作 B】宏定义与常量
 * =========================================================================
 */
#define KEY_CNT			1		/* 申请设备号个数 */
#define KEY_NAME		"key"	/* 设备节点名称 (/dev/key) */

/* 自定义按键值 */
#define KEY0VALUE		0XF0	/* 按键按下时，返回给应用层的键值 */
#define INVAKEY			0X00	/* 无效/未按下的按键值 */

/* =========================================================================
 *  【核心结构】自定义设备结构体
 * =========================================================================
 */
struct key_dev{
	dev_t devid;			/* 设备号 */
	struct cdev cdev;		/* 字符设备结构 */
	struct class *class;	/* 设备类 */
	struct device *device;	/* 设备实例 */
	int major;				/* 主设备号 */
	int minor;				/* 次设备号 */
	struct device_node	*nd;/* 设备树中的按键节点 */
	int key_gpio;			/* 按键对应的 GPIO 编号 */
	atomic_t keyvalue;		/* 按键值原子变量，保证读取时的原子保护 */	
};

struct key_dev keydev;		/* 定义全局按键设备变量 */

/* =========================================================================
 *  【硬件配置】初始化按键的 GPIO 引脚
 * =========================================================================
 */
/**
 * @description	: 从设备树获取并配置按键 IO
 * @param 		: 无
 * @return 		: 0 成功; 负值 失败
 */
static int keyio_init(void)
{
	/* 1、根据路径获取设备树中的按键节点 `/key` */
	keydev.nd = of_find_node_by_path("/key");
	if (keydev.nd == NULL) {
		return -EINVAL;
	}

	/* 2、从节点属性获取 "key-gpio" 对应的 GPIO 编号 */
	keydev.key_gpio = of_get_named_gpio(keydev.nd, "key-gpio", 0);
	if (keydev.key_gpio < 0) {
		printk("can't get key0\r\n");
		return -EINVAL;
	}
	printk("key_gpio=%d\r\n", keydev.key_gpio);
	
	/* 3、向内核申请该 GPIO 引脚的独占使用权，标识名字为 "key0" */
	gpio_request(keydev.key_gpio, "key0");
	
	/* 4、将该引脚配置为输入模式 */
	gpio_direction_input(keydev.key_gpio);
	return 0;
}

/* =========================================================================
 *  【字符设备操作函数】file_operations 成员实现
 * =========================================================================
 */

/**
 * @description		: 打开设备
 * @param - inode 	: inode 指针
 * @param - filp 	: 文件指针
 * @return 			: 0 成功; 负值 失败
 */
static int key_open(struct inode *inode, struct file *filp)
{
	int ret = 0;
	filp->private_data = &keydev; 	/* 设置文件私有数据 */

	/* 
	 * 每次应用层打开设备时，均执行 IO 的初始化配置。
	 * 在此函数中完成设备树解析、GPIO 申请和配置输入操作。
	 */
	ret = keyio_init();				/* 初始化按键IO */
	if (ret < 0) {
		return ret;
	}

	return 0;
}

/**
 * @description		: 从设备读取数据 (按键状态检测核心)
 * @param - filp 	: 文件指针
 * @param - buf 	: 用户空间的数据接收缓冲区指针
 * @param - cnt 	: 接收缓冲区大小
 * @param - offt 	: 偏移量
 * @return 			: 成功拷贝的字节数，负值代表失败
 */
static ssize_t key_read(struct file *filp, char __user *buf, size_t cnt, loff_t *offt)
{
	int ret = 0;
	int value;
	struct key_dev *dev = filp->private_data;

	/* 
	 * 1. gpio_get_value 读取引脚当前电平。
	 *    - 如果电平为 0，说明按键正处于按下状态。
	 */
	if (gpio_get_value(dev->key_gpio) == 0) { 		/* key0按下 */
		/* 
		 * 【警告：CPU 忙等待死循环】
		 * 如果按键一直没有释放，引脚电平为 0，`gpio_get_value` 返回 0，`!` 运算为真，
		 * 此时进程会卡在 while 死循环中，霸占 CPU 资源进行轮询，直至用户抬起按键。
		 */
		while(!gpio_get_value(dev->key_gpio));		/* 等待按键释放 (电平回到 1) */
		
		/* 确认释放后，将原子键值置为 KEY0VALUE */
		atomic_set(&dev->keyvalue, KEY0VALUE);	
	} else {	
		/* 如果未检测到按下，直接将原子键值设为无效值 */
		atomic_set(&dev->keyvalue, INVAKEY);		
	}

	/* 2. 读取原子变量中的按键值，并使用 copy_to_user 安全地发送给用户空间 */
	value = atomic_read(&dev->keyvalue);
	ret = copy_to_user(buf, &value, sizeof(value));
	return ret; /* 返回拷贝字节数，若成功应返回 0 (未成功拷贝的字节数) */
}

/**
 * @description		: 向设备写数据
 */
static ssize_t key_write(struct file *filp, const char __user *buf, size_t cnt, loff_t *offt)
{
	/* 按键是输入设备，不允许写入操作 */
	return 0;
}

/**
 * @description		: 关闭/释放设备
 */
static int key_release(struct inode *inode, struct file *filp)
{
	return 0;
}

/* 
 * 字符设备操作接口关联
 */
static struct file_operations key_fops = {
	.owner = THIS_MODULE,
	.open = key_open,
	.read = key_read,
	.write = key_write,
	.release = 	key_release,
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
static int __init mykey_init(void)
{
	/* 初始化按键值原子变量为无效值 */
	atomic_set(&keydev.keyvalue, INVAKEY);

	/* ----------------------------------------------------
	 *  字符设备驱动注册与自动创建设备节点
	 * ----------------------------------------------------
	 */
	/* 1、申请设备号 */
	if (keydev.major) {		/* 静态 */
		keydev.devid = MKDEV(keydev.major, 0);
		register_chrdev_region(keydev.devid, KEY_CNT, KEY_NAME);
	} else {						/* 动态 */
		alloc_chrdev_region(&keydev.devid, 0, KEY_CNT, KEY_NAME);	
		keydev.major = MAJOR(keydev.devid);	
		keydev.minor = MINOR(keydev.devid);	
	}
	
	/* 2、初始化 cdev */
	keydev.cdev.owner = THIS_MODULE;
	cdev_init(&keydev.cdev, &key_fops);
	
	/* 3、注册 cdev */
	cdev_add(&keydev.cdev, keydev.devid, KEY_CNT);

	/* 4、自动创建类 */
	keydev.class = class_create(THIS_MODULE, KEY_NAME);
	if (IS_ERR(keydev.class)) {
		return PTR_ERR(keydev.class);
	}

	/* 5、自动创建设备 (生成 `/dev/key` 节点) */
	keydev.device = device_create(keydev.class, NULL, keydev.devid, NULL, KEY_NAME);
	if (IS_ERR(keydev.device)) {
		return PTR_ERR(keydev.device);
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
static void __exit mykey_exit(void)
{
	/* 1、释放之前申请的 GPIO 资源 */
	gpio_free(keydev.key_gpio);

	/* 2、注销字符设备驱动 */
	cdev_del(&keydev.cdev);
	unregister_chrdev_region(keydev.devid, KEY_CNT);

	/* 3、注销设备类与实例 */
	device_destroy(keydev.class, keydev.devid);
	class_destroy(keydev.class);
}

/*
 * 入口和出口向内核注册
 */
module_init(mykey_init);
module_exit(mykey_exit);

/* 
 * 模块信息
 */
MODULE_LICENSE("GPL");
MODULE_AUTHOR("zuozhongkai");
