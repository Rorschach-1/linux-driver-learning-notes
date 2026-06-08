/*
 * ============================================================================
 * 【17_platform —— Platform 设备端驱动实验】
 * ============================================================================
 *
 * 一、Linux 设备驱动的分离与分层思想
 * ──────────────────────────────
 *   在传统的字符设备驱动中，我们把“硬件资源描述”（如 GPIO 引脚、寄存器物理地址）
 *   和“硬件驱动逻辑”（如 ioremap、寄存器读写、字符设备注册）写在同一个文件里。
 *   这种做法的缺点很明显：如果硬件寄存器地址变了，或者换了另外一块芯片，我们就必须
 *   修改整个驱动的源码。
 *
 *   为了提高驱动代码的重用性，Linux 引入了 **设备-总线-驱动** 匹配模型。它将驱动分为两部分：
 *   1. 【设备端 (Device)】：负责描述硬件资源（如寄存器基地址、中断号、GPIO引脚等）。
 *                          本文件 leddevice.c 就是用来描述并注册 LED 的硬件资源的。
 *   2. 【驱动端 (Driver)】：负责驱动逻辑（如初始化字符设备、实现 open/write 等操作接口、
 *                          申请中断、地址映射等）。由 leddriver.c 实现。
 *
 *   两者通过【总线 (Bus)】进行关联。当设备和驱动在总线上“碰面”且名字匹配时，
 *   总线就会调用驱动的 .probe() 函数，驱动就可以从设备中获取硬件资源并初始化设备。
 *
 * 二、什么是 Platform 平台总线？
 * ─────────────────────────
 *   在 SoC 芯片内部，很多外设（如 I2C、SPI、GPIO、UART、LCD）并不是通过物理总线（如 PCI、USB）
 *   连接的，它们直接挂在 CPU 的内存总线上。为了给这些外设也套用“设备-总线-驱动”模型，
 *   Linux 虚拟出了一条 **Platform 平台总线**（对应的结构体为 platform_bus_type）。
 *
 *   · 对应的设备结构体：struct platform_device
 *   · 对应的驱动结构体：struct platform_driver
 *
 * 三、本文件（leddevice.c）的核心要点
 * ────────────────────────────────
 *   1) 定义资源数组 struct resource led_resources[]：
 *      把 LED 使用的 CCM、GPIO 复用、电气特性、DR、GDIR 寄存器物理地址全部填入。
 *   2) 定义设备结构体 struct platform_device leddevice：
 *      设置名字为 "imx6ul-led"，并绑定上面定义的资源数组。
 *   3) 提供 release 回调函数：
 *      告诉内核在卸载该设备时如何清理。Linux 要求 platform 设备必须实现此回调，否则卸载时会报警告。
 *   4) 在模块加载和卸载函数中调用：
 *      platform_device_register()   —— 向内核注册平台设备
 *      platform_device_unregister() —— 向内核注销平台设备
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
#include <linux/platform_device.h> /* 🔑 引入 Platform 总线相关的头文件 */
#include <asm/mach/map.h>
#include <asm/uaccess.h>
#include <asm/io.h>

/***************************************************************
Copyright © ALIENTEK Co., Ltd. 1998-2029. All rights reserved.
文件名		: leddevice.c
作者	  	: 左忠凯
版本	   	: V1.0
描述	   	: platform设备，负责描述和注册硬件寄存器资源
其他	   	: 无
论坛 	   	: www.openedv.com
日志	   	: 初版V1.0 2019/8/13 左忠凯创建
***************************************************************/

/* 
 * I.MX6ULL GPIO1_IO03 涉及的物理寄存器地址定义
 */
#define CCM_CCGR1_BASE				(0X020C406C)	/* 时钟控制寄存器 */
#define SW_MUX_GPIO1_IO03_BASE		(0X020E0068)	/* 引脚复用配置寄存器 */
#define SW_PAD_GPIO1_IO03_BASE		(0X020E02F4)	/* 引脚电气属性配置寄存器 */
#define GPIO1_DR_BASE				(0X0209C000)	/* 数据寄存器 */
#define GPIO1_GDIR_BASE				(0X0209C004)	/* 方向寄存器 */
#define REGISTER_LENGTH				4				/* 每个寄存器占用 4 字节 */

/* ===================== release 回调函数 =====================
 *
 * 🔑 必须提供此函数！
 * 当我们调用 platform_device_unregister() 释放设备时，或者设备的引用计数归零时，
 * 内核会调用该函数。
 * 
 * ⚠️ 注意：如果不提供这个 release 函数，内核在注销设备时会打印致命警告：
 * "Device 'imx6ul-led' does not have a release() function, it is broken and must be fixed."
 * 这是因为内核需要确保设备结构体所占用的内存能够被安全释放。
 *
 * @param - dev 	: 要释放的设备结构体指针
 */
static void	led_release(struct device *dev)
{
	printk("led device released!\r\n");	
}

/* ===================== 设备资源信息数组 =====================
 *
 * 🔑 核心结构：struct resource
 * 它是 Linux 描述硬件资源的标准方式。常见资源类型（flags）：
 * · IORESOURCE_MEM ：内存/寄存器空间（常用）
 * · IORESOURCE_IRQ ：中断资源
 * · IORESOURCE_DMA ：DMA 通道
 * · IORESOURCE_IO  ：X86特有的 IO 端口空间
 *
 * 驱动端（leddriver.c）将通过 platform_get_resource() 接口依次获取这些资源。
 */
static struct resource led_resources[] = {
	[0] = {
		.start 	= CCM_CCGR1_BASE,
		.end 	= (CCM_CCGR1_BASE + REGISTER_LENGTH - 1),
		.flags 	= IORESOURCE_MEM,	/* 寄存器内存资源 */
	},	
	[1] = {
		.start	= SW_MUX_GPIO1_IO03_BASE,
		.end	= (SW_MUX_GPIO1_IO03_BASE + REGISTER_LENGTH - 1),
		.flags	= IORESOURCE_MEM,
	},
	[2] = {
		.start	= SW_PAD_GPIO1_IO03_BASE,
		.end	= (SW_PAD_GPIO1_IO03_BASE + REGISTER_LENGTH - 1),
		.flags	= IORESOURCE_MEM,
	},
	[3] = {
		.start	= GPIO1_DR_BASE,
		.end	= (GPIO1_DR_BASE + REGISTER_LENGTH - 1),
		.flags	= IORESOURCE_MEM,
	},
	[4] = {
		.start	= GPIO1_GDIR_BASE,
		.end	= (GPIO1_GDIR_BASE + REGISTER_LENGTH - 1),
		.flags	= IORESOURCE_MEM,
	},
};

/* ===================== platform 设备结构体 =====================
 *
 * 🔑 核心结构：struct platform_device
 * 
 * 主要数数域说明：
 * · name          ：设备名称。🔑 必须和 platform_driver.driver.name 保持完全一致！
 *                   平台总线就是靠这个名字来进行设备和驱动的匹配的。
 * · id            ：设备ID。如果为 -1，表示只有一个此类设备。
 *                   如果是 0、1、2... 则用于区分同名但有多个实例的设备（如 "imx6ul-led.0" 等）。
 * · dev.release   ：绑定设备释放回调函数。
 * · resource      ：指向该设备所使用的物理资源数组。
 * · num_resources ：资源数量（使用 ARRAY_SIZE 宏自动计算）。
 */
static struct platform_device leddevice = {
	.name = "imx6ul-led",	/* 匹配关键字 */
	.id = -1,
	.dev = {
		.release = &led_release,
	},
	.num_resources = ARRAY_SIZE(led_resources),
	.resource = led_resources,
};
		
/* ===================== 设备模块加载函数 ===================== */
static int __init leddevice_init(void)
{
	/* 🔑 向内核注册平台设备
	 * 成功后，可以在开发板的 /sys/devices/platform/ 目录下看到 "imx6ul-led" 目录。
	 */
	return platform_device_register(&leddevice);
}

/* ===================== 设备模块卸载函数 ===================== */
static void __exit leddevice_exit(void)
{
	/* 🔑 从内核中注销平台设备 */
	platform_device_unregister(&leddevice);
}

module_init(leddevice_init);
module_exit(leddevice_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("zuozhongkai");
