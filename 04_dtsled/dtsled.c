/*
 * ╔═══════════════════════════════════════════════════════════════════════════╗
 * ║         Linux 字符设备驱动 —— 基于设备树（Device Tree）的 LED 驱动          ║
 * ║                                                                         ║
 * ║  本文件是 Linux 驱动学习的 **第四个例程**。                                ║
 * ║  相比前三个例程，本例程引入了 Linux 驱动开发极其重要的技术 —— **设备树**。  ║
 * ║                                                                         ║
 * ║  【核心理念：代码与硬件信息分离】                                        ║
 * ║    - 在之前的例程中，SoC 寄存器的物理地址（如 0x020C406C 等）都是写死在   ║
 * ║      驱动源码中的。若硬件设计变更，就必须修改并重新编译驱动。           ║
 * ║    - 设备树（Device Tree）将这些硬件配置信息（寄存器地址、大小等）抽离  ║
 * ║      到特殊的文本文件（.dts）中。                                       ║
 * ║    - 驱动程序在运行时，通过内核提供的 OF 函数（Open Firmware）动态解析    ║
 * ║      这些硬件参数，从而初始化硬件。                                     ║
 * ╚═══════════════════════════════════════════════════════════════════════════╝
 *
 * ┌──────────────────────────────────────────────────────────────────────┐
 * │            设备树节点结构（本例程对应的 .dts 节点配置示例）            │
 * ├──────────────────────────────────────────────────────────────────────┤
 * │                                                                    │
 * │  在 IMX6ULL 对应的设备树文件（如 imx6ull-alientek-alpha.dts）中添加： │
 * │                                                                    │
 * │    alphaled {                                                      │
 * │        #address-cells = <1>;                                       │
 * │        #size-cells = <1>;                                          │
 * │        compatible = "atkalpha-led";                                │
 * │        status = "okay";                                            │
 * │        reg = < 0X020C406C 0X04      /* CCM_CCGR1 基址及大小 */       │
 * │                0X020E0068 0X04      /* SW_MUX_GPIO1_IO03 */        │
 * │                0X020E02F4 0X04      /* SW_PAD_GPIO1_IO03 */        │
 * │                0X0209C000 0X04      /* GPIO1_DR */                 │
 * │                0X0209C004 0X04 >;   /* GPIO1_GDIR */               │
 * │    };                                                              │
 * │                                                                    │
 * └──────────────────────────────────────────────────────────────────────┘
 *
 * ┌──────────────────────────────────────────────────────────────────────┐
 * │            本例核心新知识点：OF 操作函数 与 of_iomap                  │
 * ├──────────────────────────────────────────────────────────────────────┤
 * │                                                                    │
 * │  1. of_find_node_by_path(path)：                                    │
 * │     根据设备树路径（如 "/alphaled"）在整个设备树中查找到对应的节点。     │
 * │                                                                    │
 * │  2. of_find_property(np, name, lenp)：                             │
 * │     查找指定节点的属性对象（返回 struct property 指针）。               │
 * │                                                                    │
 * │  3. of_property_read_string(np, propname, out_string)：             │
 * │     获取属性中包含的字符串值（如获取 status 属性的值）。               │
 * │                                                                    │
 * │  4. of_property_read_u32_array(np, propname, out_values, sz)：       │
 * │     读取 reg 等 u32 数组属性。                                       │
 * │                                                                    │
 * │  5. of_iomap(np, index)：【极简映射 API】                           │
 * │     - 传统方式：先用 OF 函数读取 reg 里的物理地址和大小，然后再调用    │
 * │       ioremap 进行映射，步骤繁琐。                                    │
 * │     - 现代方式：直接通过 of_iomap(np, index) 传入节点和 reg 索引。内核   │
 * │       会自动解析 reg 属性中第 index 个地址范围，并自动进行 ioremap 映射 │
 * │       返回映射后的虚拟地址指针。                                      │
 * │                                                                    │
 * └──────────────────────────────────────────────────────────────────────┘
 */

/* =========================================================================
 *  【准备工作 A】头文件包含
 * =========================================================================
 */
#include <linux/types.h>    /* 内核基本数据类型定义 (如 u8, u32, dev_t 等)     */
#include <linux/kernel.h>   /* printk() —— 内核日志打印函数                     */
#include <linux/delay.h>    /* 延时函数包含: mdelay(), udelay() 等             */
#include <linux/ide.h>      /* 内核通用头文件 (包括内存拷贝、错误码等)          */
#include <linux/init.h>     /* module_init / module_exit 宏定义                */
#include <linux/module.h>   /* MODULE_LICENSE, MODULE_AUTHOR 等模块信息宏      */
#include <linux/errno.h>    /* 错误码定义                                       */
#include <linux/gpio.h>     /* GPIO 接口头文件                                  */
#include <linux/cdev.h>     /* struct cdev 结构及 cdev_init / cdev_add API      */
#include <linux/device.h>   /* class_create / device_create 自动建节点 API     */
#include <linux/of.h>       /* 设备树操作的核心头文件，声明了绝大多数 OF 函数   */
#include <linux/of_address.h>/* 声明了 of_iomap 地址映射函数                     */

#include <asm/mach/map.h>   /* 物理地址映射相关定义                            */
#include <asm/uaccess.h>    /* 用户空间与内核空间数据拷贝 API (copy_from_user) */
#include <asm/io.h>         /* ioremap/iounmap, readl/writel 寄存器读写函数    */

/***************************************************************
Copyright © ALIENTEK Co., Ltd. 1998-2029. All rights reserved.
文件名		: dtsled.c
作者	  	: 左忠凯
版本	   	: V1.0
描述	   	: LED驱动文件。
其他	   	: 无
论坛 	   	: www.openedv.com
日志	   	: 初版V1.0 2019/7/9 左忠凯创建
***************************************************************/

/* =========================================================================
 *  【准备工作 B】宏定义与常量
 * =========================================================================
 */
#define DTSLED_CNT			1		  	/* 设备号个数：本驱动仅控制 1 个 LED */
#define DTSLED_NAME			"dtsled"	/* 设备名字，自动生成的设备节点为 /dev/dtsled */
#define LEDOFF 					0			/* 关灯状态命令值 */
#define LEDON 					1			/* 开灯状态命令值 */

/* 
 * 映射后的寄存器虚拟地址指针 (由设备树解析并映射后赋值，取代硬编码地址)
 */
static void __iomem *IMX6U_CCM_CCGR1;
static void __iomem *SW_MUX_GPIO1_IO03;
static void __iomem *SW_PAD_GPIO1_IO03;
static void __iomem *GPIO1_DR;
static void __iomem *GPIO1_GDIR;

/* =========================================================================
 *  【核心结构】自定义设备结构体
 * =========================================================================
 */
struct dtsled_dev{
	dev_t devid;			/* 设备号 (主设备号 + 次设备号合成)             */
	struct cdev cdev;		/* 字符设备结构体，内核用它来管理和定位字符设备   */
	struct class *class;	/* 设备类指针，用于自动创建设备节点             */
	struct device *device;	/* 设备指针，用于自动创建设备节点               */
	int major;				/* 主设备号                                     */
	int minor;				/* 次设备号                                     */
	struct device_node	*nd;/* 设备树中的设备节点指针，存放解析到的 /alphaled 节点 */
};

struct dtsled_dev dtsled;	/* 定义全局 LED 设备结构体变量 */

/* =========================================================================
 *  【底层硬件函数】控制 LED 灯的物理状态
 * =========================================================================
 */
/**
 * @description		: LED打开/关闭
 * @param - sta 	: LEDON 打开LED(引脚拉低)，LEDOFF 关闭LED(引脚拉高)
 * @return 			: 无
 */
void led_switch(u8 sta)
{
	u32 val = 0;
	if(sta == LEDON) {
		/* GPIO1_IO03 输出低电平：清除 DR 寄存器第 3 位 */
		val = readl(GPIO1_DR);
		val &= ~(1 << 3);	
		writel(val, GPIO1_DR);
	}else if(sta == LEDOFF) {
		/* GPIO1_IO03 输出高电平：置位 DR 寄存器第 3 位 */
		val = readl(GPIO1_DR);
		val |= (1 << 3);	
		writel(val, GPIO1_DR);
	}	
}

/* =========================================================================
 *  【字符设备操作函数】file_operations 成员实现
 * =========================================================================
 */

/**
 * @description		: 打开设备
 * @param - inode 	: 传递给驱动的 inode 节点
 * @param - filp 	: 设备文件指针
 * @return 			: 0 成功; 其他 失败
 */
static int led_open(struct inode *inode, struct file *filp)
{
	/* 将全局设备结构体挂载到私有数据上，实现面向对象式的模块设计 */
	filp->private_data = &dtsled; /* 设置私有数据 */
	return 0;
}

/**
 * @description		: 从设备读取数据 
 * @param - filp 	: 设备文件指针
 * @param - buf 	: 用户空间的数据缓冲区指针
 * @param - cnt 	: 要读取的数据长度
 * @param - offt 	: 偏移量
 * @return 			: 读取的字节数，如果为负值，表示读取失败
 */
static ssize_t led_read(struct file *filp, char __user *buf, size_t cnt, loff_t *offt)
{
	return 0;
}

/**
 * @description		: 向设备写数据 (控制 LED 状态)
 * @param - filp 	: 设备文件指针，可通过 filp->private_data 获取设备结构体
 * @param - buf 	: 用户空间写过来的数据缓冲区指针
 * @param - cnt 	: 写入的数据长度
 * @param - offt 	: 偏移量
 * @return 			: 写入的字节数，如果为负值，表示写入失败
 */
static ssize_t led_write(struct file *filp, const char __user *buf, size_t cnt, loff_t *offt)
{
	int retvalue;
	unsigned char databuf[1];
	unsigned char ledstat;

	/* 从用户空间拷贝控制状态值 */
	retvalue = copy_from_user(databuf, buf, cnt);
	if(retvalue < 0) {
		printk("kernel write failed!\r\n");
		return -EFAULT;
	}

	ledstat = databuf[0];		/* 获取状态值 */

	if(ledstat == LEDON) {	
		led_switch(LEDON);		/* 打开LED灯 */
	} else if(ledstat == LEDOFF) {
		led_switch(LEDOFF);	/* 关闭LED灯 */
	}
	return 0;
}

/**
 * @description		: 关闭/释放设备
 * @param - inode 	: inode 节点
 * @param - filp 	: 打开的设备文件指针
 * @return 			: 0 成功
 */
static int led_release(struct inode *inode, struct file *filp)
{
	return 0;
}

/* 
 * 关联系统调用的字符设备操作函数结构体
 */
static struct file_operations dtsled_fops = {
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
 * @description	: 驱动入口函数，在加载模块时执行
 * @param 		: 无
 * @return 		: 0 成功; 其他 失败
 */
static int __init led_init(void)
{
	u32 val = 0;
	int ret;
	u32 regdata[14];
	const char *str;
	struct property *proper;

	/* ----------------------------------------------------
	 *  第一部分：从设备树中获取属性数据 (OF API 演示)
	 * ----------------------------------------------------
	 */

	/* 1、获取设备节点：根据路径 "/alphaled" 寻找节点并初始化 nd 指针 */
	dtsled.nd = of_find_node_by_path("/alphaled");
	if(dtsled.nd == NULL) {
		printk("alphaled node nost find!\r\n");
		return -EINVAL; /* 返回无效参数错误 */
	} else {
		printk("alphaled node find!\r\n");
	}

	/* 2、获取 compatible 属性内容（仅作为演示如何读取属性） */
	proper = of_find_property(dtsled.nd, "compatible", NULL);
	if(proper == NULL) {
		printk("compatible property find failed\r\n");
	} else {
		printk("compatible = %s\r\n", (char*)proper->value);
	}

	/* 3、获取 status 属性内容（读取字符串属性） */
	ret = of_property_read_string(dtsled.nd, "status", &str);
	if(ret < 0){
		printk("status read failed!\r\n");
	} else {
		printk("status = %s\r\n",str);
	}

	/* 4、获取 reg 属性内容（读取 32 位整型数组属性） 
	 * 设备树里 reg 共有 5 组物理基地址及长度，共 10 个 u32 元素。
	 */
	ret = of_property_read_u32_array(dtsled.nd, "reg", regdata, 10);
	if(ret < 0) {
		printk("reg property read failed!\r\n");
	} else {
		u8 i = 0;
		printk("reg data:\r\n");
		for(i = 0; i < 10; i++)
			printk("%#X ", regdata[i]);
		printk("\r\n");
	}

	/* ----------------------------------------------------
	 *  第二部分：寄存器虚拟地址映射
	 * ----------------------------------------------------
	 */
#if 0
	/* 【方式一（传统方式）】：使用从 reg 属性中读出的物理地址手动进行 ioremap 映射 */
	IMX6U_CCM_CCGR1 = ioremap(regdata[0], regdata[1]);
	SW_MUX_GPIO1_IO03 = ioremap(regdata[2], regdata[3]);
  	SW_PAD_GPIO1_IO03 = ioremap(regdata[4], regdata[5]);
	GPIO1_DR = ioremap(regdata[6], regdata[7]);
	GPIO1_GDIR = ioremap(regdata[8], regdata[9]);
#else
	/* 【方式二（现代方式，推荐）】：使用 of_iomap 极简映射 API
	 * 内核会自动读取 reg 属性中对应索引（从 0 开始）的物理地址和大小，并自动完成 ioremap。
	 * 索引 0: CCM_CCGR1 寄存器
	 * 索引 1: SW_MUX_GPIO1_IO03 寄存器
	 * 索引 2: SW_PAD_GPIO1_IO03 寄存器
	 * 索引 3: GPIO1_DR 寄存器
	 * 索引 4: GPIO1_GDIR 寄存器
	 */
	IMX6U_CCM_CCGR1 = of_iomap(dtsled.nd, 0);
	SW_MUX_GPIO1_IO03 = of_iomap(dtsled.nd, 1);
  	SW_PAD_GPIO1_IO03 = of_iomap(dtsled.nd, 2);
	GPIO1_DR = of_iomap(dtsled.nd, 3);
	GPIO1_GDIR = of_iomap(dtsled.nd, 4);
#endif

	/* ----------------------------------------------------
	 *  第三部分：初始化 LED 硬件外设
	 * ----------------------------------------------------
	 */
	/* 1、使能GPIO1时钟 (CCM_CCGR1 寄存器的 bit[27:26] 设为 11) */
	val = readl(IMX6U_CCM_CCGR1);
	val &= ~(3 << 26);	/* 清除以前的设置 */
	val |= (3 << 26);	/* 设置新值 */
	writel(val, IMX6U_CCM_CCGR1);

	/* 2、设置复用功能：复用为 GPIO1_IO03 */
	writel(5, SW_MUX_GPIO1_IO03);
	
	/* 3、设置引脚电气属性 SW_PAD_GPIO1_IO03 
	 * 写入值 0x10B0 的电气配置：关闭迟滞、默认100K下拉、使能Keeper、100MHz速率、驱动能力R0/6、低翻转率
	 */
	writel(0x10B0, SW_PAD_GPIO1_IO03);

	/* 4、设置GPIO1_IO03为输出功能 (GPIO1_GDIR 的 bit[3] 置 1) */
	val = readl(GPIO1_GDIR);
	val &= ~(1 << 3);	/* 清除先前设置 */
	val |= (1 << 3);	/* 设置为输出 */
	writel(val, GPIO1_GDIR);

	/* 5、默认关闭LED (DR 寄存器第 3 位置 1，引脚输出高电平) */
	val = readl(GPIO1_DR);
	val |= (1 << 3);	
	writel(val, GPIO1_DR);

	/* ----------------------------------------------------
	 *  第四部分：注册新字符设备与自动创建设备节点
	 * ----------------------------------------------------
	 */
	/* 1、构建/申请设备号 */
	if (dtsled.major) {		/*  定义了设备号 */
		dtsled.devid = MKDEV(dtsled.major, 0);
		register_chrdev_region(dtsled.devid, DTSLED_CNT, DTSLED_NAME);
	} else {						/* 没有定义设备号 */
		alloc_chrdev_region(&dtsled.devid, 0, DTSLED_CNT, DTSLED_NAME);	/* 动态申请设备号 */
		dtsled.major = MAJOR(dtsled.devid);	/* 获取分配的主设备号 */
		dtsled.minor = MINOR(dtsled.devid);	/* 获取分配的次设备号 */
	}
	printk("dtsled major=%d,minor=%d\r\n",dtsled.major, dtsled.minor);	
	
	/* 2、初始化 cdev 结构体并绑定 file_operations */
	dtsled.cdev.owner = THIS_MODULE;
	cdev_init(&dtsled.cdev, &dtsled_fops);
	
	/* 3、向内核添加 cdev 使之生效 */
	cdev_add(&dtsled.cdev, dtsled.devid, DTSLED_CNT);

	/* 4、自动创建类 (在 /sys/class 下) */
	dtsled.class = class_create(THIS_MODULE, DTSLED_NAME);
	if (IS_ERR(dtsled.class)) {
		cdev_del(&dtsled.cdev);
		unregister_chrdev_region(dtsled.devid, DTSLED_CNT);
		return PTR_ERR(dtsled.class);
	}

	/* 5、自动创建设备 (udev/mdev 随后在 /dev 目录下自动生成 /dev/dtsled 节点) */
	dtsled.device = device_create(dtsled.class, NULL, dtsled.devid, NULL, DTSLED_NAME);
	if (IS_ERR(dtsled.device)) {
		class_destroy(dtsled.class);
		cdev_del(&dtsled.cdev);
		unregister_chrdev_region(dtsled.devid, DTSLED_CNT);
		return PTR_ERR(dtsled.device);
	}
	
	return 0;
}

/* =========================================================================
 *  【模块卸载】驱动出口函数 __exit
 * =========================================================================
 */
/**
 * @description	: 驱动出口函数，在卸载驱动时执行
 * @param 		: 无
 * @return 		: 无
 */
static void __exit led_exit(void)
{
	/* 1、取消寄存器物理地址映射，释放页表空间 */
	/* 无论是 ioremap 还是 of_iomap 映射的虚拟地址，卸载时都必须用 iounmap 取消映射 */
	iounmap(IMX6U_CCM_CCGR1);
	iounmap(SW_MUX_GPIO1_IO03);
	iounmap(SW_PAD_GPIO1_IO03);
	iounmap(GPIO1_DR);
	iounmap(GPIO1_GDIR);

	/* 2、自动创建节点的逆向清理：销毁设备节点和类 */
	device_destroy(dtsled.class, dtsled.devid); /* 删除 /dev/dtsled 设备文件 */
	class_destroy(dtsled.class);                 /* 销毁类 */

	/* 3、注销字符设备驱动及其设备号 */
	cdev_del(&dtsled.cdev);                        /* 从内核字符设备管理中移除 cdev */
	unregister_chrdev_region(dtsled.devid, DTSLED_CNT); /* 释放设备号 */
}

/*
 * 将入口和出口函数向内核模块框架注册
 */
module_init(led_init);
module_exit(led_exit);

/*
 * 驱动基本信息描述声明
 */
MODULE_LICENSE("GPL");
MODULE_AUTHOR("zuozhongkai");
