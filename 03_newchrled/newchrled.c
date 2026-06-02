/*
 * ╔═══════════════════════════════════════════════════════════════════════════╗
 * ║        Linux 字符设备驱动 —— 新字符设备注册 API 与自动创建设备节点          ║
 * ║                                                                         ║
 * ║  本文件是 Linux 驱动学习的 **第三个例程**。                                ║
 * ║  相比第 2 个例程（led，直接寄存器操作），本例程引入了两个关键的升级：     ║
 * ║                                                                         ║
 * ║  1. 【现代字符设备注册 API】                                            ║
 * ║     废弃了旧的 register_chrdev()，改用 cdev_init() + cdev_add()         ║
 * ║     配合 alloc_chrdev_region() 实现更细粒度、更规范的设备号管理。        ║
 * ║                                                                         ║
 * ║  2. 【自动创建设备节点】                                                ║
 * ║     利用 class_create() 和 device_create()，配合系统中的 udev/mdev，    ║
 * ║     在驱动加载（insmod）时自动在 /dev/ 下生成设备节点，无需手动 mknod。  ║
 * ╚═══════════════════════════════════════════════════════════════════════════╝
 *
 * ┌──────────────────────────────────────────────────────────────────────┐
 * │         核心升级一：新字符设备注册机制 (cdev 与 设备号管理)             │
 * ├──────────────────────────────────────────────────────────────────────┤
 * │                                                                    │
 * │  【旧 API (register_chrdev) 的缺陷】                                 │
 * │    - 必须指定或由系统自动分配一个主设备号，但它会一次性霸占该主设备号   │
 * │      下的所有 256 个次设备号 (0-255)。这会造成极大的设备号资源浪费。    │
 * │                                                                    │
 * │  【新 API (现代方式) 的优势】                                       │
 * │    - 可以按需申请设备号个数（如本例只需 1 个设备号）。                  │
 * │    - 支持静态注册和动态申请：                                           │
 * │      - 静态申请：register_chrdev_region()                               │
 * │      - 动态申请：alloc_chrdev_region()                                  │
 * │    - 使用 struct cdev 结构体代表一个字符设备，并用 cdev_add() 注册。    │
 * │                                                                    │
 * │  【新旧注册流程对比】                                                │
 * │    ● 旧方式：                                                        │
 * │      register_chrdev(major, name, &fops)                            │
 * │                                                                    │
 * │    ● 新方式：                                                        │
 * │      ① 申请/定义设备号: alloc_chrdev_region() / register_chrdev_region│
 * │      ② 初始化 cdev 结构体: cdev_init(&cdev, &fops)                     │
 * │      ③ 向内核添加 cdev: cdev_add(&cdev, devid, count)                 │
 * │                                                                    │
 * └──────────────────────────────────────────────────────────────────────┘
 *
 * ┌──────────────────────────────────────────────────────────────────────┐
 * │         核心升级二：自动创建设备节点 (class 与 device)                  │
 * ├──────────────────────────────────────────────────────────────────────┤
 * │                                                                    │
 * │  【问题】之前我们加载完驱动后，必须手动执行 mknod /dev/led c 200 0。     │
 * │         这不仅繁琐，而且在实际产品发布时极其不便。                     │
 * │                                                                    │
 * │  【原理】Linux 的 class 机制与 udev（嵌入式中常用 mdev）机制合作：       │
 * │    1. class_create()：在内核中创建一个"设备类"（在 /sys/class/ 下）     │
 * │    2. device_create()：在该类下创建一个"设备"（在 /sys/class/cls/下）   │
 * │    3. 当内核中设备被创建后，内核会向用户空间发送 uevent 消息。           │
 * │    4. 用户空间的守护进程（mdev/udev）监听到消息，自动根据设备的主次设备号│
 * │       在 /dev/ 目录下创建同名的设备节点文件。                          │
 * │                                                                    │
 * └──────────────────────────────────────────────────────────────────────┘
 *
 * ┌──────────────────────────────────────────────────────────────────────┐
 * │         核心升级三：filp->private_data (私有数据)                      │
 * ├──────────────────────────────────────────────────────────────────────┤
 * │                                                                    │
 * │  【做法】在 open 函数中：filp->private_data = &newchrled_dev;         │
 * │                                                                    │
 * │  【意义】这是编写复杂 Linux 驱动的标准设计模式。                        │
 * │         1. 避免使用全局变量：如果系统有多个相同的设备，每个设备的私有数据  │
 * │            不同。在 open 里把对应的设备结构体指针挂载到 file 的          │
 * │            private_data 成员中。                                     │
 * │         2. 传递上下文：在随后的 read、write、release 函数中，可以直接通过│
 * │            filp->private_data 取得对应的设备结构体，实现面向对象的设计。 │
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
#include <linux/ide.h>      /* 杂项定义（包括 copy_to_user, copy_from_user 等）*/
#include <linux/init.h>     /* module_init / module_exit 宏的定义             */
#include <linux/module.h>   /* MODULE_LICENSE, MODULE_AUTHOR 等模块信息声明宏  */
#include <linux/errno.h>    /* 内核错误码定义 (如 -EFAULT, -ENOMEM)            */
#include <linux/gpio.h>     /* GPIO 操作相关的头文件                           */
#include <linux/cdev.h>     /* struct cdev 及新字符设备 API (cdev_init/add)     */
#include <linux/device.h>   /* class_create / device_create 自动创建节点 API   */

#include <asm/mach/map.h>   /* 物理地址映射相关定义                            */
#include <asm/uaccess.h>    /* 用户空间与内核空间数据拷贝 API (copy_from_user) */
#include <asm/io.h>         /* ioremap/iounmap, readl/writel 寄存器读写函数    */

/***************************************************************
Copyright © ALIENTEK Co., Ltd. 1998-2029. All rights reserved.
文件名		: newchrled.c
作者	  	: 左忠凯
版本	   	: V1.0
描述	   	: LED驱动文件。
其他	   	: 无
论坛 	   	: www.openedv.com
日志	   	: 初版V1.0 2019/6/27 左忠凯创建
***************************************************************/

/* =========================================================================
 *  【准备工作 B】宏定义与常量
 * =========================================================================
 */
#define NEWCHRLED_CNT			1		  	/* 申请设备号的个数：本驱动仅控制 1 个 LED */
#define NEWCHRLED_NAME			"newchrled"	/* 设备名字，自动生成的节点为 /dev/newchrled */
#define LEDOFF 					0			/* 关灯状态值 */
#define LEDON 					1			/* 开灯状态值 */
 
/*
 * IMX6ULL 寄存器物理内存基地址 (用于直接控制 GPIO1_IO03 对应的硬件引脚)
 */
#define CCM_CCGR1_BASE				(0X020C406C)	/* 时钟控制寄存器：控制 GPIO1 的时钟使能 */
#define SW_MUX_GPIO1_IO03_BASE		(0X020E0068)	/* 复用配置寄存器：将 GPIO1_IO03 复用为普通 GPIO */
#define SW_PAD_GPIO1_IO03_BASE		(0X020E02F4)	/* 电气属性寄存器：设置引脚驱动能力、上下拉等属性 */
#define GPIO1_DR_BASE				(0X0209C000)	/* 数据寄存器：控制引脚的输出高低电平 */
#define GPIO1_GDIR_BASE				(0X0209C004)	/* 方向寄存器：控制引脚是输入还是输出模式 */

/* 
 * 映射后的虚拟地址指针静态全局变量 (内核开启 MMU 后，必须通过这些虚拟指针操作硬件)
 */
static void __iomem *IMX6U_CCM_CCGR1;
static void __iomem *SW_MUX_GPIO1_IO03;
static void __iomem *SW_PAD_GPIO1_IO03;
static void __iomem *GPIO1_DR;
static void __iomem *GPIO1_GDIR;

/* =========================================================================
 *  【核心结构】自定义设备结构体
 * =========================================================================
 *
 *  在编写较规范的 Linux 驱动时，习惯将设备相关的所有资源/状态变量
 *  封装进一个结构体中，方便统一管理，同时也契合了面向对象的设计思想。
 */
struct newchrled_dev{
	dev_t devid;			/* 设备号 (主设备号 + 次设备号合成的 32 位值)   */
	struct cdev cdev;		/* 字符设备结构体，内核用它来管理和定位字符设备   */
	struct class *class;	/* 设备类指针，用于自动创建设备节点             */
	struct device *device;	/* 设备指针，用于自动创建设备节点               */
	int major;				/* 主设备号 (如果为 0，则动态分配；否则静态指定)*/
	int minor;				/* 次设备号 (一般默认为 0)                      */
};

struct newchrled_dev newchrled;	/* 定义一个全局的 LED 设备结构体变量 */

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
		/* 
		 * 点亮 LED：GPIO1_IO03 输出低电平
		 * 1. readl() 读取当前 DR 寄存器的 32 位值。
		 * 2. 清零第 3 位 (val &= ~(1 << 3))。
		 * 3. writel() 将新值写回 DR 寄存器。
		 */
		val = readl(GPIO1_DR);
		val &= ~(1 << 3);	
		writel(val, GPIO1_DR);
	}else if(sta == LEDOFF) {
		/* 
		 * 熄灭 LED：GPIO1_IO03 输出高电平
		 * 1. readl() 读取当前 DR 寄存器的 32 位值。
		 * 2. 置位第 3 位 (val |= (1 << 3))。
		 * 3. writel() 将新值写回 DR 寄存器。
		 */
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
 * @param - inode 	: 传递给驱动的 inode (内核中代表具体文件的对象)
 * @param - filp 	: 设备文件指针，本例的核心是使用其 private_data 成员
 * @return 			: 0 成功; 其他 失败
 */
static int led_open(struct inode *inode, struct file *filp)
{
	/* 
	 * 【关键知识点：挂载私有数据】
	 * 将本驱动的全局设备结构体指针 &newchrled 赋值给文件结构体的 private_data。
	 * 这样在之后的 read/write/release 函数中，无需使用全局变量，
	 * 即可通过 filp->private_data 直接取得当前打开的设备结构体。
	 */
	filp->private_data = &newchrled; /* 设置私有数据 */
	return 0;
}

/**
 * @description		: 从设备读取数据 
 * @param - filp 	: 要打开的设备文件指针(文件描述符在内核中的映射)
 * @param - buf 	: 返回给用户空间的数据缓冲区指针
 * @param - cnt 	: 要读取的数据长度
 * @param - offt 	: 相对于文件首地址的偏移量
 * @return 			: 读取的字节数，如果为负值，表示读取失败
 */
static ssize_t led_read(struct file *filp, char __user *buf, size_t cnt, loff_t *offt)
{
	/* LED 驱动一般不需要向上层返回数据，所以返回 0 即可 */
	return 0;
}

/**
 * @description		: 向设备写数据 (用户空间下发命令控制 LED 亮灭)
 * @param - filp 	: 设备文件指针，可以通过 filp->private_data 访问设备结构体
 * @param - buf 	: 要写给设备写入的用户空间数据缓冲区指针
 * @param - cnt 	: 要写入的数据长度
 * @param - offt 	: 相对于文件首地址的偏移量
 * @return 			: 写入的字节数，如果为负值，表示写入失败
 */
static ssize_t led_write(struct file *filp, const char __user *buf, size_t cnt, loff_t *offt)
{
	int retvalue;
	unsigned char databuf[1];
	unsigned char ledstat;

	/* 
	 * 【安全屏障】copy_from_user
	 * 用户空间与内核空间的内存是完全隔离的，驱动不能直接解引用 buf。
	 * 必须使用 copy_from_user 把用户空间的 buf 拷贝到内核空间的 databuf 中。
	 * 返回值为未成功拷贝的字节数，如果成功拷贝则返回 0。
	 */
	retvalue = copy_from_user(databuf, buf, cnt);
	if(retvalue < 0) {
		printk("kernel write failed!\r\n");
		return -EFAULT; /* 返回地址错误 */
	}

	ledstat = databuf[0];		/* 获取用户写入的状态值 (0 或 1) */

	/* 判断状态值，调用底层控制函数操作 GPIO */
	if(ledstat == LEDON) {	
		led_switch(LEDON);		/* 打开LED灯 */
	} else if(ledstat == LEDOFF) {
		led_switch(LEDOFF);	/* 关闭LED灯 */
	}
	return 0;
}

/**
 * @description		: 关闭/释放设备
 * @param - inode 	: 对应的 inode 节点
 * @param - filp 	: 要关闭的设备文件指针
 * @return 			: 0 成功; 其他 失败
 */
static int led_release(struct inode *inode, struct file *filp)
{
	/* 本驱动无需要特别清理的打开标志，直接返回 0 */
	return 0;
}

/* 
 * 设备操作函数结构体 (file_operations)
 * 将内核的文件系统系统调用接口 (open, read, write 等) 关联到具体的驱动实现函数。
 */
static struct file_operations newchrled_fops = {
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
 * @description	: 驱动入口函数，在加载驱动 (insmod) 时执行
 * @param 		: 无
 * @return 		: 0 成功; 其他 失败
 */
static int __init led_init(void)
{
	u32 val = 0;

	/* ----------------------------------------------------
	 *  第一部分：初始化硬件外设 (GPIO1_IO03 LED控制)
	 * ----------------------------------------------------
	 */
	/* 1、寄存器地址映射：将 SoC 的 32 位物理地址转换为内核可直接访问的虚拟地址 */
  	IMX6U_CCM_CCGR1 = ioremap(CCM_CCGR1_BASE, 4);
	SW_MUX_GPIO1_IO03 = ioremap(SW_MUX_GPIO1_IO03_BASE, 4);
  	SW_PAD_GPIO1_IO03 = ioremap(SW_PAD_GPIO1_IO03_BASE, 4);
	GPIO1_DR = ioremap(GPIO1_DR_BASE, 4);
	GPIO1_GDIR = ioremap(GPIO1_GDIR_BASE, 4);

	/* 2、使能 GPIO1 时钟 (CCM_CCGR1 寄存器的 bit[27:26] 设为 11) */
	val = readl(IMX6U_CCM_CCGR1);
	val &= ~(3 << 26);	/* 清除以前的设置 */
	val |= (3 << 26);	/* 设置为 11，表示时钟在所有模式下都使能 */
	writel(val, IMX6U_CCM_CCGR1);

	/* 3、设置 GPIO1_IO03 的复用功能：将其复用为普通的 GPIO1_IO03 (写入 5/ALT5) */
	writel(5, SW_MUX_GPIO1_IO03);
	
	/* 
	 * 4、寄存器 SW_PAD_GPIO1_IO03 设置 IO 电气属性
	 * 写入值 0x10B0 的二进制分析如下：
	 * bit [16]   : 0 HYS关闭 (迟滞比较器)
	 * bit [15:14]: 00 默认 100k 下拉
	 * bit [13]   : 0 keeper 功能 (保持上一次的电平)
	 * bit [12]   : 1 pull/keeper使能
	 * bit [11]   : 0 关闭开路输出 (Open Drain)
	 * bit [7:6]  : 10 速度为 100MHz
	 * bit [5:3]  : 110 R0/6驱动能力 (约 40 欧姆驱动，能力强)
	 * bit [0]    : 0 低转换率 (Slow Slew Rate，减少电磁干扰 EMI)
	 */
	writel(0x10B0, SW_PAD_GPIO1_IO03);

	/* 5、设置 GPIO1_IO03 为输出方向 (GDIR 寄存器的 bit[3] 置 1) */
	val = readl(GPIO1_GDIR);
	val &= ~(1 << 3);	/* 清除先前设置 */
	val |= (1 << 3);	/* 设置为 1 → 输出模式 */
	writel(val, GPIO1_GDIR);

	/* 6、默认关闭 LED (DR 寄存器的 bit[3] 置 1，引脚输出高电平) */
	val = readl(GPIO1_DR);
	val |= (1 << 3);	
	writel(val, GPIO1_DR);

	/* ----------------------------------------------------
	 *  第二部分：新字符设备注册与设备号申请
	 * ----------------------------------------------------
	 */
	/* 1、构建/申请设备号 */
	if (newchrled.major) {		
		/* 静态指定设备号：如果我们在模块外部或者结构体中初始化了主设备号 */
		newchrled.devid = MKDEV(newchrled.major, 0); /* 组合主设备号与次设备号(0) */
		register_chrdev_region(newchrled.devid, NEWCHRLED_CNT, NEWCHRLED_NAME);
	} else {						
		/* 动态分配设备号：未指定主设备号时，由内核自动找空闲的主设备号分配 */
		alloc_chrdev_region(&newchrled.devid, 0, NEWCHRLED_CNT, NEWCHRLED_NAME);	
		newchrled.major = MAJOR(newchrled.devid);	/* 从 dev_t 中提取出主设备号 */
		newchrled.minor = MINOR(newchrled.devid);	/* 从 dev_t 中提取出次设备号 */
	}
	printk("newchrled major=%d,minor=%d\r\n",newchrled.major, newchrled.minor);	
	
	/* 2、初始化 cdev 字符设备结构体 */
	newchrled.cdev.owner = THIS_MODULE;
	cdev_init(&newchrled.cdev, &newchrled_fops); /* 关联 file_operations 操作函数集 */
	
	/* 3、向内核添加 cdev 设备，使该字符设备在系统中生效 */
	cdev_add(&newchrled.cdev, newchrled.devid, NEWCHRLED_CNT);

	/* ----------------------------------------------------
	 *  第三部分：自动创建设备节点
	 * ----------------------------------------------------
	 */
	/* 4、创建设备类 (class)
	 * 在 /sys/class 目录下创建名为 "newchrled" 的子目录，
	 * 这是自动创建设备节点的第一步。
	 */
	newchrled.class = class_create(THIS_MODULE, NEWCHRLED_NAME);
	if (IS_ERR(newchrled.class)) {
		/* 若创建类失败，释放先前申请的字符设备与设备号，防止内核资源泄漏 */
		cdev_del(&newchrled.cdev);
		unregister_chrdev_region(newchrled.devid, NEWCHRLED_CNT);
		return PTR_ERR(newchrled.class);
	}

	/* 5、创建设备 (device)
	 * 该函数会在 /sys/class/newchrled 目录下创建一个对应的设备文件。
	 * 随后系统的 udev/mdev 机制监测到此事件，会在 /dev/ 目录下自动创建名为 "newchrled" 的设备文件。
	 */
	newchrled.device = device_create(newchrled.class, NULL, newchrled.devid, NULL, NEWCHRLED_NAME);
	if (IS_ERR(newchrled.device)) {
		/* 若创建设备失败，销毁已经创建的类，并清理字符设备 */
		class_destroy(newchrled.class);
		cdev_del(&newchrled.cdev);
		unregister_chrdev_region(newchrled.devid, NEWCHRLED_CNT);
		return PTR_ERR(newchrled.device);
	}
	
	return 0;
}

/* =========================================================================
 *  【模块卸载】驱动出口函数 __exit
 * =========================================================================
 */
/**
 * @description	: 驱动出口函数，在卸载驱动 (rmmod) 时执行
 * @param 		: 无
 * @return 		: 无
 */
static void __exit led_exit(void)
{
	/* 
	 * 清理原则：逆序注销/释放所有在 led_init 中初始化或申请过的资源。
	 */

	/* 1、取消 SoC 寄存器物理地址到虚拟地址的映射，释放页表资源 */
	iounmap(IMX6U_CCM_CCGR1);
	iounmap(SW_MUX_GPIO1_IO03);
	iounmap(SW_PAD_GPIO1_IO03);
	iounmap(GPIO1_DR);
	iounmap(GPIO1_GDIR);

	/* 2、销毁自动创建的设备节点相关资源 */
	device_destroy(newchrled.class, newchrled.devid); /* 自动删除 /dev/newchrled 节点 */
	class_destroy(newchrled.class);                   /* 销毁类 */

	/* 3、注销字符设备驱动 */
	cdev_del(&newchrled.cdev);                          /* 从内核中删除字符设备对象 */
	unregister_chrdev_region(newchrled.devid, NEWCHRLED_CNT); /* 释放申请的设备号 */
}

/*
 * 将自定义的入口和出口函数注册给 Linux 内核模块框架
 */
module_init(led_init); /* 指定模块加载时的入口函数 */
module_exit(led_exit); /* 指定模块卸载时的出口函数 */

/* 
 * 模块授权与作者声明 (GPL 协议声明是驱动开源及正常加载运行的必要条件)
 */
MODULE_LICENSE("GPL");
MODULE_AUTHOR("zuozhongkai");
