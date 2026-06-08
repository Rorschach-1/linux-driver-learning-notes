/*
 * ============================================================================
 * 【17_platform —— Platform 驱动端驱动实验】
 * ============================================================================
 *
 * 一、什么是 Platform 驱动？
 * ───────────────────────
 *   在 Linux 平台总线模型中，当总线（platform_bus_type）检测到有一个设备（platform_device）
 *   和一个驱动（platform_driver）的名字（.name）匹配时，就会将两者“绑定”，并自动执行驱动的
 *   **.probe() 回调函数**。
 *
 *   本文件 leddriver.c 实现的就是驱动端。它的核心职责是：
 *   1) 声明一个 struct platform_driver，指定名字为 "imx6ul-led"，并实现 .probe 和 .remove 回调。
 *   2) 在 .probe 函数中：
 *      · 🔑 通过 platform_get_resource() 获取设备端（leddevice.c）传递过来的物理寄存器资源。
 *      · 通过 ioremap() 进行物理地址到虚拟地址的映射。
 *      · 初始化 GPIO1_IO03 硬件（开启时钟、复用配置、电气属性配置、设置输出）。
 *      · 注册传统的字符设备，自动创建设备节点 /dev/platled，供应用层访问。
 *   3) 在 .remove 函数中：
 *      · 清理硬件映射（iounmap）。
 *      · 注销字符设备，释放设备号，销毁设备节点。
 *   4) 使用 platform_driver_register() 注册该平台驱动。
 *
 * 二、设备与驱动的加载顺序
 * ───────────────────────
 *   在平台总线模型中，设备（leddevice.ko）和驱动（leddriver.ko）的加载顺序是任意的：
 *   · 先加载设备，再加载驱动：驱动加载时总线遍历设备链表匹配，匹配成功执行 .probe()。
 *   · 先加载驱动，再加载设备：设备加载时总线遍历驱动链表匹配，匹配成功执行 .probe()。
 *   
 *   卸载时，注销任何一方都会导致总线调用驱动的 .remove()。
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
#include <linux/platform_device.h> /* 🔑 Platform 核心头文件 */
#include <asm/mach/map.h>
#include <asm/uaccess.h>
#include <asm/io.h>

/***************************************************************
Copyright © ALIENTEK Co., Ltd. 1998-2029. All rights reserved.
文件名		: leddriver.c
作者	  	: 左忠凯
版本	   	: V1.0
描述	   	: platform驱动，负责提取寄存器资源、初始化硬件及字符设备注册
其他	   	: 无
论坛 	   	: www.openedv.com
日志	   	: 初版V1.0 2019/8/13 左忠凯创建
***************************************************************/

#define LEDDEV_CNT		1			/* 设备号长度 	*/
#define LEDDEV_NAME		"platled"	/* 在 /dev 下自动创建的设备节点名字 */
#define LEDOFF 			0
#define LEDON 			1

/* 
 * 寄存器虚拟地址指针（在 probe 中通过 ioremap 映射）
 */
static void __iomem *IMX6U_CCM_CCGR1;
static void __iomem *SW_MUX_GPIO1_IO03;
static void __iomem *SW_PAD_GPIO1_IO03;
static void __iomem *GPIO1_DR;
static void __iomem *GPIO1_GDIR;

/* leddev设备结构体 */
struct leddev_dev{
	dev_t devid;			/* 设备号		*/
	struct cdev cdev;		/* cdev结构体	*/
	struct class *class;	/* 类 			*/
	struct device *device;	/* 设备			*/
	int major;				/* 主设备号		*/		
};

struct leddev_dev leddev; 	/* led设备实例 */

/*
 * @description		: LED打开/关闭
 * @param - sta 	: LEDON(1) 打开LED，LEDOFF(0) 关闭LED
 * @return 			: 无
 */
void led0_switch(u8 sta)
{
	u32 val = 0;
	if(sta == LEDON){
		val = readl(GPIO1_DR);
		val &= ~(1 << 3);	/* GPIO1_IO03 输出低电平，点亮 LED */
		writel(val, GPIO1_DR);
	}else if(sta == LEDOFF){
		val = readl(GPIO1_DR);
		val |= (1 << 3);	/* GPIO1_IO03 输出高电平，熄灭 LED */
		writel(val, GPIO1_DR);
	}	
}

/*
 * @description		: 打开设备
 * @param - inode 	: 传递给驱动的inode
 * @param - filp 	: 设备文件结构体
 * @return 			: 0 成功
 */
static int led_open(struct inode *inode, struct file *filp)
{
	filp->private_data = &leddev; /* 设置私有数据，方便 write 函数中调用 */
	return 0;
}

/*
 * @description		: 向设备写数据（控制 LED 灯的亮灭）
 * @param - filp 	: 设备文件
 * @param - buf 	: 用户空间缓冲区
 * @param - cnt 	: 写入数据长度
 * @param - offt 	: 文件偏移量
 * @return 			: 成功写入的字节数，负数表示失败
 */
static ssize_t led_write(struct file *filp, const char __user *buf, size_t cnt, loff_t *offt)
{
	int retvalue;
	unsigned char databuf[1];
	unsigned char ledstat;

	retvalue = copy_from_user(databuf, buf, cnt);
	if(retvalue < 0) {
		return -EFAULT;
	}

	ledstat = databuf[0];		/* 获取状态值（0 代表关，1 代表开） */
	if(ledstat == LEDON) {
		led0_switch(LEDON);		/* 打开LED灯 */
	}else if(ledstat == LEDOFF) {
		led0_switch(LEDOFF);	/* 关闭LED灯 */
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
 * 🔑 核心知识点：当平台总线匹配好设备与驱动后，此函数会被调用。
 *
 * 主要任务：
 * 1. 【获取资源】：从 platform_device 获取寄存器物理基地址。
 * 2. 【物理映射】：通过 ioremap 转换为内核虚拟地址。
 * 3. 【硬件初始化】：配置 GPIO 时钟、复用和输出方向。
 * 4. 【字符设备注册】：生成设备号，cdev_add，class_create，device_create。
 *
 * @param - dev 	: 匹配上的平台设备结构体指针（里面带着硬件资源）
 * @return 			: 0 成功; 其他负值 失败
 */
static int led_probe(struct platform_device *dev)
{	
	int i = 0;
	int ressize[5];
	u32 val = 0;
	struct resource *ledsource[5];

	printk("led driver and device has matched!\r\n");
	
	/* 1、获取资源
	 * 
	 * 🔑 使用 platform_get_resource() 函数来获取指定的资源：
	 *   struct resource *platform_get_resource(struct platform_device *dev,
	 *                                          unsigned int type,
	 *                                          unsigned int num)
	 *   - dev  : 平台设备
	 *   - type : 资源类型（例如 IORESOURCE_MEM 表示内存资源）
	 *   - num  : 资源的索引号（即对应设备中 led_resources 数组的下标）
	 */
	for (i = 0; i < 5; i++) {
		ledsource[i] = platform_get_resource(dev, IORESOURCE_MEM, i); /* 依次获取 MEM 类型资源 */
		if (!ledsource[i]) {
			dev_err(&dev->dev, "No MEM resource for index %d\n", i);
			return -ENXIO;
		}
		ressize[i] = resource_size(ledsource[i]); /* 🔑 获取资源大小（通常为 4 字节） */
	}	

	/* 2、初始化 LED (寄存器虚拟地址映射)
	 *
	 * 使用从设备资源中提取出来的物理基地址 ledsource[i]->start 进行 ioremap 映射。
	 * 这实现了真正的“驱动逻辑（内核地址操作）与硬件信息（物理基地址）解耦”。
	 */
 	IMX6U_CCM_CCGR1 = ioremap(ledsource[0]->start, ressize[0]);
	SW_MUX_GPIO1_IO03 = ioremap(ledsource[1]->start, ressize[1]);
  	SW_PAD_GPIO1_IO03 = ioremap(ledsource[2]->start, ressize[2]);
	GPIO1_DR = ioremap(ledsource[3]->start, ressize[3]);
	GPIO1_GDIR = ioremap(ledsource[4]->start, ressize[4]);
	
	/* 开启 GPIO1 时钟 */
	val = readl(IMX6U_CCM_CCGR1);
	val &= ~(3 << 26);				/* 清除以前的设置 */
	val |= (3 << 26);				/* 设置为 3 (0b11)，表示该时钟在任何模式下均开启 */
	writel(val, IMX6U_CCM_CCGR1);

	/* 设置 GPIO1_IO03 引脚复用功能，复用为普通的 GPIO 模式（写入 5） */
	writel(5, SW_MUX_GPIO1_IO03);
	
	/* 设置 GPIO1_IO03 的电气属性（阻抗、驱动能力、速度等参数） */
	writel(0x10B0, SW_PAD_GPIO1_IO03);

	/* 设置 GPIO1_IO03 为输出方向 */
	val = readl(GPIO1_GDIR);
	val &= ~(1 << 3);			
	val |= (1 << 3);			/* Bit3 置 1，设为输出 */
	writel(val, GPIO1_GDIR);

	/* 默认关闭 LED0（输出高电平） */
	val = readl(GPIO1_DR);
	val |= (1 << 3) ;	
	writel(val, GPIO1_DR);
	
	/* 3、注册字符设备驱动 */
	/* 3.1、创建设备号 */
	if (leddev.major) {		
		leddev.devid = MKDEV(leddev.major, 0);
		register_chrdev_region(leddev.devid, LEDDEV_CNT, LEDDEV_NAME);
	} else {						
		alloc_chrdev_region(&leddev.devid, 0, LEDDEV_CNT, LEDDEV_NAME);	/* 动态申请设备号 */
		leddev.major = MAJOR(leddev.devid);	/* 获取主设备号 */
	}
	
	/* 3.2、初始化 cdev */
	leddev.cdev.owner = THIS_MODULE;
	cdev_init(&leddev.cdev, &led_fops);
	
	/* 3.3、添加一个 cdev */
	cdev_add(&leddev.cdev, leddev.devid, LEDDEV_CNT);

	/* 3.4、创建类 */
	leddev.class = class_create(THIS_MODULE, LEDDEV_NAME);
	if (IS_ERR(leddev.class)) {
		return PTR_ERR(leddev.class);
	}

	/* 3.5、创建设备节点 /dev/platled */
	leddev.device = device_create(leddev.class, NULL, leddev.devid, NULL, LEDDEV_NAME);
	if (IS_ERR(leddev.device)) {
		return PTR_ERR(leddev.device);
	}

	return 0;
}

/* ===================== Platform .remove 回调函数 =====================
 *
 * 🔑 核心知识点：当平台设备被注销或平台驱动被卸载时，此函数会被调用。
 *
 * 主要任务：
 * 1. 【取消内存映射】：iounmap 所有已映射的虚拟地址指针。
 * 2. 【注销字符设备】：cdev_del, unregister_chrdev_region, destroy class & device。
 *
 * @param - dev 	: 要注销的平台设备结构体指针
 * @return 			: 0 成功
 */
static int led_remove(struct platform_device *dev)
{
	printk("led driver remove and clean up resources!\r\n");
	
	/* 1、取消虚拟地址映射 */
	iounmap(IMX6U_CCM_CCGR1);
	iounmap(SW_MUX_GPIO1_IO03);
	iounmap(SW_PAD_GPIO1_IO03);
	iounmap(GPIO1_DR);
	iounmap(GPIO1_GDIR);

	/* 2、清理并销毁字符设备 */
	cdev_del(&leddev.cdev);
	unregister_chrdev_region(leddev.devid, LEDDEV_CNT);
	device_destroy(leddev.class, leddev.devid);
	class_destroy(leddev.class);
	
	return 0;
}

/* ===================== Platform 驱动结构体 =====================
 *
 * 🔑 核心结构：struct platform_driver
 *
 * 主要数数域说明：
 * · driver.name   ：驱动名字。🔑 必须和 platform_device.name 相同，总线依靠这个名字在设备树/老设备模式下完成配对！
 * · probe         ：绑定匹配成功后的 probe 函数。
 * · remove        ：绑定注销清理时的 remove 函数。
 */
static struct platform_driver led_driver = {
	.driver		= {
		.name	= "imx6ul-led",			/* 🔑 用于匹配设备的名子 */
	},
	.probe		= led_probe,
	.remove		= led_remove,
};
		
/* ===================== 驱动模块加载函数 ===================== */
static int __init leddriver_init(void)
{
	/* 🔑 向内核注册平台驱动 */
	return platform_driver_register(&led_driver);
}

/* ===================== 驱动模块卸载函数 ===================== */
static void __exit leddriver_exit(void)
{
	/* 🔑 从内核注销平台驱动 */
	platform_driver_unregister(&led_driver);
}

module_init(leddriver_init);
module_exit(leddriver_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("zuozhongkai");
