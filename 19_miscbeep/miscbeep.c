/*
 * ============================================================================
 * 【19_miscbeep —— MISC 杂项设备驱动实验】
 * ============================================================================
 *
 * 一、什么是 MISC 杂项设备？
 * ────────────────────────
 *   在 Linux 驱动中，有一些设备（如 ADC、蜂鸣器、触摸屏、按键等）它们不属于传统的某一大类外设。
 *   Linux 内核为此定义了一个通用的字符设备大类 —— **MISC（杂项）设备**。
 *
 *   MISC 杂项设备本质上还是传统的字符设备，但它有以下显著特征：
 *   1) 🔑 **共享主设备号**：所有杂项设备都共享主设备号 **10**。
 *   2) **子设备号区分**：不同的杂项设备通过不同的**子设备号 (Minor Number)** 进行区分。
 *   3) 🔑 **极简化注册流程**：
 *      在传统字符设备中，我们必须：
 *        alloc_chrdev_region() -> cdev_init() -> cdev_add() -> class_create() -> device_create()
 *      在杂项设备中，我们只需要填好 `struct miscdevice` 结构体，
 *      并直接调用 `misc_register(&beep_miscdev)`，内核就会自动替我们完成上面所有的步骤，并在
 *      `/dev/` 下自动创建指定的设备节点文件！
 *      同样，注销时只需调用 `misc_deregister(&beep_miscdev)` 即可。
 *
 * 二、本实验的结构与流程
 * ────────────────────
 *   本实验将 **Platform 设备驱动** 与 **MISC 驱动框架** 结合起来：
 *   1) 内核启动时解析设备树，通过 `compatible = "atkalpha-beep"` 属性匹配本平台驱动（struct platform_driver）。
 *   2) 匹配成功后执行 `.probe()` 函数：
 *      · 🔑 通过 OF API 获取设备树中的 beep-gpio 编号。
 *      · 初始化该 GPIO 并配置为输出方向。
 *      · 🔑 调用 `misc_register()` 注册杂项设备，自动生成设备节点 `/dev/miscbeep`。
 *   3) 应用层通过向 `/dev/miscbeep` 写入 `1` 或 `0` 来控制蜂鸣器的鸣叫与停止。
 *   4) 当驱动卸载时执行 `.remove()`：
 *      · 关闭蜂鸣器。
 *      · 调用 `misc_deregister()` 注销杂项设备。
 *
 * ============================================================================
 */

#include <linux/types.h>
#include <linux/kernel.h>
#include <linux/delay.h>
#include <linux/ide.h>
#include <linux/init.h>
#include <linux/module.h>
#include <linux/errno.h>
#include <linux/gpio.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_gpio.h>
#include <linux/platform_device.h>
#include <linux/miscdevice.h> /* 🔑 引入 MISC 设备相关的头文件 */
#include <asm/mach/map.h>
#include <asm/uaccess.h>
#include <asm/io.h>

/***************************************************************
Copyright © ALIENTEK Co., Ltd. 1998-2029. All rights reserved.
文件名		: miscbeep.c
作者	  	: 左忠凯
版本	   	: V1.0
描述	   	: 采用MISC框架的蜂鸣器平台驱动程序。
其他	   	: 无
论坛 	   	: www.openedv.com
日志	   	: 初版V1.0 2019/8/20 左忠凯创建
***************************************************************/

#define MISCBEEP_NAME		"miscbeep"	/* 自动生成的设备节点名字：/dev/miscbeep */
#define MISCBEEP_MINOR		144			/* 🔑 手动指定的子设备号（主设备号固定为 10） */
#define BEEPOFF 			0			/* 关闭蜂鸣器 */
#define BEEPON 				1			/* 开启蜂鸣器 */

/* miscbeep设备结构体 */
struct miscbeep_dev{
	dev_t devid;			/* 设备号 */
	struct cdev cdev;		/* cdev结构 */
	struct class *class;	/* 类 */
	struct device *device;	/* 设备 */
	struct device_node	*nd; /* 设备树节点 */
	int beep_gpio;			/* beep所使用的全局 GPIO 编号 */
};

struct miscbeep_dev miscbeep;		/* beep设备实例 */

/*
 * @description		: 打开设备
 * @param - inode 	: 传递给驱动的 inode
 * @param - filp 	: 设备文件结构体
 * @return 			: 0 成功
 */
static int miscbeep_open(struct inode *inode, struct file *filp)
{
	filp->private_data = &miscbeep; /* 设置私有数据，便于 write 函数直接获取 */
	return 0;
}

/*
 * @description		: 向设备写数据（控制蜂鸣器状态）
 * @param - filp 	: 设备文件
 * @param - buf 	: 用户空间缓冲区
 * @param - cnt 	: 写入数据长度
 * @param - offt 	: 文件偏移
 * @return 			: 成功写入的字节数，负数表示失败
 */
static ssize_t miscbeep_write(struct file *filp, const char __user *buf, size_t cnt, loff_t *offt)
{
	int retvalue;
	unsigned char databuf[1];
	unsigned char beepstat;
	struct miscbeep_dev *dev = filp->private_data;

	retvalue = copy_from_user(databuf, buf, cnt);
	if(retvalue < 0) {
		printk("kernel write failed!\r\n");
		return -EFAULT;
	}

	beepstat = databuf[0];		/* 获取用户状态控制值 */
	if(beepstat == BEEPON) {	
		gpio_set_value(dev->beep_gpio, 0);	/* 输出低电平，开启蜂鸣器 */
	} else if(beepstat == BEEPOFF) {
		gpio_set_value(dev->beep_gpio, 1);	/* 输出高电平，关闭蜂鸣器 */
	}
	return 0;
}

/* 设备操作函数集 */
static struct file_operations miscbeep_fops = {
	.owner = THIS_MODULE,
	.open = miscbeep_open,
	.write = miscbeep_write,
};

/* ===================== MISC 杂项设备描述结构体 =====================
 *
 * 🔑 核心结构体：struct miscdevice
 *
 * 主要域说明：
 * · minor ：子设备号。设置为 MISCBEEP_MINOR (144)。
 *            也可以设置为 MISC_DYNAMIC_MINOR，由内核动态分配一个空闲子设备号。
 * · name  ：设备名字。内核以此名字在 `/dev/` 下自动创建对应的设备文件节点（/dev/miscbeep）。
 * · fops  ：绑定对应的设备操作函数集。
 */
static struct miscdevice beep_miscdev = {
	.minor = MISCBEEP_MINOR,
	.name = MISCBEEP_NAME,
	.fops = &miscbeep_fops,
};

/* ===================== Platform .probe 回调函数 =====================
 *
 * 🔑 核心任务：当平台总线匹配到支持设备树的驱动与节点时，此函数执行。
 *
 * 1. 【解析设备树节点】：获取内核从设备树中解析出的 "/beep" 节点。
 * 2. 【解析 GPIO 属性】：从节点属性中获取蜂鸣器的 GPIO 全局编号。
 * 3. 【配置 GPIO】：利用 GPIO 子系统配置为输出，并默认输出高电平（关闭蜂鸣器）。
 * 4. 【注册 MISC 杂项设备】：使用 `misc_register` 完成驱动注册和节点自动创建。
 *
 * @param - dev 	: 匹配上的平台设备指针
 * @return 			: 0 成功; 其他负值 失败
 */
static int miscbeep_probe(struct platform_device *dev)
{
	int ret = 0;

	printk("beep driver and device was matched!\r\n");
	
	/* 1、获取设备节点 */
	miscbeep.nd = of_find_node_by_path("/beep");
	if(miscbeep.nd == NULL) {
		printk("beep node not found!\r\n");
		return -EINVAL;
	} 

	/* 2、从设备树中解析得到蜂鸣器的 GPIO 引脚编号 */
	miscbeep.beep_gpio = of_get_named_gpio(miscbeep.nd, "beep-gpio", 0);
	if(miscbeep.beep_gpio < 0) {
		printk("can't get beep-gpio\r\n");
		return -EINVAL;
	}

	/* 3、申请使用该 GPIO 引脚，防止冲突 */
	ret = gpio_request(miscbeep.beep_gpio, "beep");
	if(ret < 0) {
		printk("gpio request failed!\r\n");
		return ret;
	}

	/* 4、设置该 GPIO 方向为输出，且默认输出高电平（关闭蜂鸣器） */
	ret = gpio_direction_output(miscbeep.beep_gpio, 1);
	if(ret < 0) {
		printk("can't set gpio direction!\r\n");
		gpio_free(miscbeep.beep_gpio);
		return ret;
	}
	
	/* 5、🔑 核心步骤：向内核注册 MISC 杂项设备
	 *
	 * 这一步成功执行后，内核会自动将我们注册的信息加入系统杂项设备链表，
	 * 并在 /dev 下自动创建节点：/dev/miscbeep，且主设备号固定为 10，子设备号为 144。
	 */
	ret = misc_register(&beep_miscdev);
	if(ret < 0){
		printk("misc device register failed!\r\n");
		gpio_free(miscbeep.beep_gpio);
		return -EFAULT;
	}

	return 0;
}

/* ===================== Platform .remove 回调函数 =====================
 *
 * 1. 【硬件清理】：注销时输出高电平以关闭蜂鸣器，并释放 GPIO 资源。
 * 2. 【注销 MISC 杂项设备】：调用 `misc_deregister` 卸载杂项设备并自动销毁节点。
 *
 * @param - dev 	: 平台设备结构指针
 * @return 			: 0 成功
 */
static int miscbeep_remove(struct platform_device *dev)
{
	/* 1、注销设备的时候关闭蜂鸣器，并释放 GPIO */
	gpio_set_value(miscbeep.beep_gpio, 1);
	gpio_free(miscbeep.beep_gpio);

	/* 2、🔑 注销 MISC 杂项设备（自动从系统销毁 /dev/miscbeep 节点） */
	misc_deregister(&beep_miscdev);
	
	printk("miscbeep driver removed!\r\n");
	return 0;
}

/* 设备树匹配表定义 */
static const struct of_device_id beep_of_match[] = {
	{ .compatible = "atkalpha-beep" }, /* 必须与设备树节点中的 compatible 字符串完全匹配 */
	{ /* Sentinel */ }
};
 
/* platform驱动结构体 */
static struct platform_driver beep_driver = {
	.driver     = {
		.name   = "imx6ul-beep",         /* 驱动名字，如果非设备树模式则以此匹配 */
		.of_match_table = beep_of_match, /* 绑定设备树匹配表 */
	},
	.probe      = miscbeep_probe,
	.remove     = miscbeep_remove,
};

/* ===================== 驱动加载入口 ===================== */
static int __init miscbeep_init(void)
{
	/* 向内核注册平台驱动 */
	return platform_driver_register(&beep_driver);
}

/* ===================== 驱动注销出口 ===================== */
static void __exit miscbeep_exit(void)
{
	/* 从内核注销平台驱动 */
	platform_driver_unregister(&beep_driver);
}

module_init(miscbeep_init);
module_exit(miscbeep_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("zuozhongkai");
