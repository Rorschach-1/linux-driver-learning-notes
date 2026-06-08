/*
 * ============================================================================
 * 【18_dtsplatform —— 设备树 Platform 驱动实验】
 * ============================================================================
 *
 * 一、本实验与前一个（17_platform）实验的主要区别
 * ──────────────────────────────────────────────
 *   在前一个实验中，我们必须手动编写并加载设备描述模块（leddevice.c），
 *   来手动向内核注册物理寄存器资源。
 *
 *   而在现代 Linux 开发中，我们直接使用 **设备树（Device Tree）** 来描述硬件！
 *   内核在启动时会自动解析设备树文件（.dts），并根据其中的节点自动创建并注册
 *   对应的平台设备（struct platform_device）。
 *   所以：
 *   1) 🔑 **我们不再需要 leddevice.c 文件** 来定义和注册平台设备。
 *   2) 驱动与设备的匹配不再单纯依赖设备名，而是优先使用 **兼容性字符串（compatible）** 进行匹配。
 *   3) 寄存器操作被抽象化：本实验直接调用 **Linux 内核 GPIO 子系统 API**，而不需要手动去进行
 *      CCM、MUX、PAD、DR、GDIR 等寄存器的 ioremap() 虚拟地址映射，大大简化了代码结构。
 *
 * 二、DTS 设备树节点的配置回顾
 * ──────────────────────────
 *   在设备树（imx6ull-alientek-alpha.dts）中，通常有如下节点：
 *   ```dts
 *   gpioled {
 *       #address-cells = <1>;
 *       #size-cells = <1>;
 *       compatible = "atkalpha-gpioled"; // 🔑 匹配关键！必须与驱动兼容表一致
 *       status = "okay";
 *       led-gpio = <&gpio1 3 GPIO_ACTIVE_LOW>; // 描述了使用 GPIO1_IO03 且低电平有效
 *   };
 *   ```
 *
 * 三、DTS 平台驱动匹配与匹配过程
 * ───────────────────────────
 *   1) 定义设备树匹配表 static const struct of_device_id led_of_match[]：
 *      包含一个成员 `{ .compatible = "atkalpha-gpioled" }`。
 *   2) 将其绑定到平台驱动结构体：`.driver.of_match_table = led_of_match`。
 *   3) 加载本模块时，内核会自动匹配设备树中具有相同 compatible 属性值的节点。
 *   4) 匹配成功后，总线调用本驱动的 `.probe()`：
 *      · 🔑 通过 `of_find_node_by_path("/gpioled")` 获取设备树节点。
 *      · 🔑 通过 `of_get_named_gpio()` 从节点中解析并提取出引脚的 GPIO 编号。
 *      · 通过 `gpio_request()` 申请 GPIO，并设置其方向为输出模式。
 *      · 注册字符设备驱动，自动创建对应的 `/dev/dtsplatled` 节点。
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
#include <linux/of_gpio.h>
#include <linux/semaphore.h>
#include <linux/timer.h>
#include <linux/irq.h>
#include <linux/wait.h>
#include <linux/poll.h>
#include <linux/fs.h>
#include <linux/fcntl.h>
#include <linux/platform_device.h>
#include <asm/mach/map.h>
#include <asm/uaccess.h>
#include <asm/io.h>

/***************************************************************
Copyright © ALIENTEK Co., Ltd. 1998-2029. All rights reserved.
文件名		: leddriver.c
作者	  	: 左忠凯
版本	   	: V1.0
描述	   	: 设备树下的platform驱动，通过设备树匹配并调用 GPIO 子系统控制LED
其他	   	: 无
论坛 	   	: www.openedv.com
日志	   	: 初版V1.0 2019/8/13 左忠凯创建
***************************************************************/

#define LEDDEV_CNT		1				/* 设备号长度 	*/
#define LEDDEV_NAME		"dtsplatled"	/* 🔑 在 /dev 下自动创建的设备节点名字 */
#define LEDOFF 			0
#define LEDON 			1

/* leddev设备结构体 */
struct leddev_dev{
	dev_t devid;				/* 设备号		*/
	struct cdev cdev;			/* cdev结构体	*/
	struct class *class;		/* 类 			*/
	struct device *device;		/* 设备			*/
	int major;					/* 主设备号		*/	
	struct device_node *node;	/* LED在设备树中的节点描述 */
	int led0;					/* 从设备树中提取出来的 LED 灯 GPIO 编号 */
};

struct leddev_dev leddev; 		/* led设备全局实例 */

/*
 * @description		: LED打开/关闭（基于 GPIO 子系统的 gpio_set_value）
 * @param - sta 	: LEDON(1) 打开LED，LEDOFF(0) 关闭LED
 * @return 			: 无
 */
void led0_switch(u8 sta)
{
	/* 🔑 本实验中采用 GPIO 库函数直接输出电平控制，而无需手动去写寄存器 */
	if (sta == LEDON )
		gpio_set_value(leddev.led0, 0);	/* GPIO1_IO03 输出低电平，点亮 LED */
	else if (sta == LEDOFF)
		gpio_set_value(leddev.led0, 1);	/* GPIO1_IO03 输出高电平，熄灭 LED */
}

/*
 * @description		: 打开设备
 * @param - inode 	: 传递给驱动的 inode
 * @param - filp 	: 设备文件结构体
 * @return 			: 0 成功
 */
static int led_open(struct inode *inode, struct file *filp)
{
	filp->private_data = &leddev; /* 设置私有数据 */
	return 0;
}

/*
 * @description		: 向设备写数据（控制 LED 灯亮灭）
 * @param - filp 	: 设备文件
 * @param - buf 	: 用户空间缓冲区
 * @param - cnt 	: 写入数据长度
 * @param - offt 	: 文件偏移
 * @return 			: 成功写入的字节数，负值代表失败
 */
static ssize_t led_write(struct file *filp, const char __user *buf, size_t cnt, loff_t *offt)
{
	int retvalue;
	unsigned char databuf[2];
	unsigned char ledstat;

	retvalue = copy_from_user(databuf, buf, cnt);
	if(retvalue < 0) {
		printk("kernel write failed!\r\n");
		return -EFAULT;
	}
	
	ledstat = databuf[0];
	if (ledstat == LEDON) {
		led0_switch(LEDON);
	} else if (ledstat == LEDOFF) {
		led0_switch(LEDOFF);
	}
	return 0;
}

/* 设备操作函数集 */
static struct file_operations led_fops = {
	.owner = THIS_MODULE,
	.open = led_open,
	.write = led_write,
};

/* ===================== Platform .probe 回调函数 =====================
 *
 * 🔑 核心知识点：当平台总线匹配到支持设备树的驱动与节点时，此函数执行。
 *
 * 主要任务：
 * 1. 【注册字符设备】：生成设备号，cdev_add，class_create，device_create (/dev/dtsplatled)。
 * 2. 【解析设备树节点】：获取内核从设备树中解析好的对应硬件节点。
 * 3. 【解析并获取 GPIO 属性】：从节点属性中获取 LED 引脚的 GPIO 编号。
 * 4. 【申请并配置 GPIO】：使用 gpio_request() 与 gpio_direction_output() 完成引脚初始化。
 *
 * @param - dev 	: 平台设备结构体指针
 * @return 			: 0 成功; 其他负值 失败
 */
static int led_probe(struct platform_device *dev)
{	
	printk("led driver and device was matched!\r\n");
	
	/* 1、字符设备号申请 */
	if (leddev.major) {
		leddev.devid = MKDEV(leddev.major, 0);
		register_chrdev_region(leddev.devid, LEDDEV_CNT, LEDDEV_NAME);
	} else {
		alloc_chrdev_region(&leddev.devid, 0, LEDDEV_CNT, LEDDEV_NAME);
		leddev.major = MAJOR(leddev.devid);
	}

	/* 2、注册 cdev 字符设备 */
	cdev_init(&leddev.cdev, &led_fops);
	cdev_add(&leddev.cdev, leddev.devid, LEDDEV_CNT);

	/* 3、创建类 */
	leddev.class = class_create(THIS_MODULE, LEDDEV_NAME);
	if (IS_ERR(leddev.class)) {
		return PTR_ERR(leddev.class);
	}

	/* 4、创建设备节点 /dev/dtsplatled */
	leddev.device = device_create(leddev.class, NULL, leddev.devid, NULL, LEDDEV_NAME);
	if (IS_ERR(leddev.device)) {
		return PTR_ERR(leddev.device);
	}

	/* 5、初始化 GPIO 硬件 (通过解析设备树节点)
	 *
	 * 🔑 步骤一：通过路径查找到设备树中的 "/gpioled" 节点
	 */	
	leddev.node = of_find_node_by_path("/gpioled");
	if (leddev.node == NULL){
		printk("gpioled node not found!\r\n");
		return -EINVAL;
	} 
	
	/* 🔑 步骤二：从查找到的节点中获取属性为 "led-gpio" 的 GPIO 引脚编号
	 * 对应的属性在设备树中一般为：led-gpio = <&gpio1 3 GPIO_ACTIVE_LOW>;
	 * of_get_named_gpio 将其转换为 Linux 下全局唯一的整数 GPIO 编号。
	 */
	leddev.led0 = of_get_named_gpio(leddev.node, "led-gpio", 0);
	if (leddev.led0 < 0) {
		printk("can't get led-gpio\r\n");
		return -EINVAL;
	}

	/* 🔑 步骤三：向系统申请使用该 GPIO 引脚，防止多个驱动重复占用 */
	gpio_request(leddev.led0, "led0");
	
	/* 🔑 步骤四：设置该 GPIO 引脚为输出方向，默认输出高电平（关闭 LED） */
	gpio_direction_output(leddev.led0, 1); 
	
	return 0;
}

/* ===================== Platform .remove 回调函数 =====================
 *
 * 主要任务：
 * 1. 【关闭硬件并释放】：调用 gpio_set_value 关闭 LED，调用 gpio_free 释放 GPIO 资源。
 * 2. 【销毁字符设备驱动】：cdev_del, unregister_chrdev_region, destroy class & device。
 *
 * @param - dev 	: 平台设备结构体指针
 * @return 			: 0 成功
 */
static int led_remove(struct platform_device *dev)
{
	printk("led driver remove and clean up resources!\r\n");
	
	gpio_set_value(leddev.led0, 1); 	/* 卸载驱动时输出高电平，关闭 LED */
	gpio_free(leddev.led0);				/* 🔑 释放 GPIO 引脚，供其他驱动使用 */

	/* 销毁字符设备 */
	cdev_del(&leddev.cdev);
	unregister_chrdev_region(leddev.devid, LEDDEV_CNT);
	device_destroy(leddev.class, leddev.devid);
	class_destroy(leddev.class);
	return 0;
}

/* ===================== 设备树匹配表定义 =====================
 *
 * 🔑 核心结构：struct of_device_id
 * 平台总线通过遍历该表，去寻找 compatible 属性相同的设备树节点。
 * compatible 属性必须和设备树中描述的 compatible 一字不差。
 * 
 * ⚠️ 表尾必须留空成员 `{ }`（即 Sentinel 哨兵），以指示表结束。
 */
static const struct of_device_id led_of_match[] = {
	{ .compatible = "atkalpha-gpioled" },	/* 设备树节点兼容性标识 */
	{ /* Sentinel */ }
};

/* ===================== Platform 驱动结构体 ===================== */
static struct platform_driver led_driver = {
	.driver		= {
		.name	= "imx6ul-led",			/* 驱动名字，如果非设备树模式则以此匹配 */
		.of_match_table	= led_of_match, /* 🔑 绑定设备树匹配表，开启设备树匹配支持 */
	},
	.probe		= led_probe,
	.remove		= led_remove,
};
		
/* ===================== 驱动模块加载函数 ===================== */
static int __init leddriver_init(void)
{
	/* 向内核注册平台驱动 */
	return platform_driver_register(&led_driver);
}

/* ===================== 驱动模块卸载函数 ===================== */
static void __exit leddriver_exit(void)
{
	/* 从内核注销平台驱动 */
	platform_driver_unregister(&led_driver);
}

module_init(leddriver_init);
module_exit(leddriver_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("zuozhongkai");
