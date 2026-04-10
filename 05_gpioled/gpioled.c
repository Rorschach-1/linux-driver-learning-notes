/*
 * ===========================================================================
 *                          头文件包含区域
 * ===========================================================================
 *
 * 与 04_dtsled 相比，本驱动新增了 <linux/of_gpio.h>，用于从设备树中获取 GPIO
 * 编号。同时不再需要 of_iomap / ioremap 等寄存器映射操作，因为 GPIO 子系统已经
 * 封装了底层寄存器的访问。
 */
#include <linux/types.h>        /* 内核基本数据类型定义 (u8, u32, bool 等)           */
#include <linux/kernel.h>       /* printk() 等内核核心功能                           */
#include <linux/delay.h>        /* 延时函数 (mdelay, udelay 等)                     */
#include <linux/ide.h>          /* 一些杂项定义（正点原子习惯包含）                    */
#include <linux/init.h>         /* module_init / module_exit 宏                     */
#include <linux/module.h>       /* MODULE_LICENSE, MODULE_AUTHOR 等模块信息宏        */
#include <linux/errno.h>        /* 错误码定义 (EINVAL, EFAULT 等)                   */
#include <linux/gpio.h>         /* GPIO 子系统 API: gpio_request, gpio_set_value 等 */
#include <linux/cdev.h>         /* 字符设备结构体 cdev 及相关操作函数                  */
#include <linux/device.h>       /* device_create / class_create 用于自动创建设备节点   */
#include <linux/of.h>           /* 设备树操作核心 API: of_find_node_by_path 等       */
#include <linux/of_address.h>   /* of_iomap 等（本驱动未直接使用，但保留兼容性）         */
#include <linux/of_gpio.h>      /* ★ 关键头文件：of_get_named_gpio()，从设备树获取GPIO */
#include <asm/mach/map.h>       /* ARM 平台内存映射相关                              */
#include <asm/uaccess.h>        /* copy_from_user / copy_to_user 用户空间数据拷贝     */
#include <asm/io.h>             /* I/O 操作相关 (readl/writel，本驱动未直接使用)       */
/***************************************************************
Copyright © ALIENTEK Co., Ltd. 1998-2029. All rights reserved.
文件名		: gpioled.c
作者	  	: 左忠凯
版本	   	: V1.0
描述	   	: 采用pinctrl和gpio子系统驱动LED灯。
其他	   	: 无
论坛 	   	: www.openedv.com
日志	   	: 初版V1.0 2019/7/13 左忠凯创建
***************************************************************/

/* ===========================================================================
 *                          宏定义
 * ===========================================================================
 */
#define GPIOLED_CNT			1		  	/* 设备号个数：本驱动只需要 1 个设备 */
#define GPIOLED_NAME		"gpioled"	/* 设备名称，在 /dev 下显示为 gpioled */
#define LEDOFF 				0			/* 关灯命令值 */
#define LEDON 				1			/* 开灯命令值 */

/* ===========================================================================
 *                    设备结构体定义
 * ===========================================================================
 *
 * gpioled_dev 是本驱动的核心数据结构，将设备的所有资源信息封装在一起。
 * 相比 04_dtsled，这里不再有虚拟地址映射指针（如 IMX6U_CCM_CCGR1 等），
 * 取而代之的是一个简单的 led_gpio 成员（GPIO 编号），这正是使用 GPIO 子系统
 * 带来的简化。
 */
struct gpioled_dev{
	dev_t devid;			/* 设备号（包含主设备号+次设备号）                  */
	struct cdev cdev;		/* 字符设备结构体，内核用它来表示一个字符设备         */
	struct class *class;	/* 设备类指针，用于自动创建 /dev 下的设备节点         */
	struct device *device;	/* 设备指针，class_create + device_create 配合使用  */
	int major;				/* 主设备号                                       */
	int minor;				/* 次设备号                                       */
	struct device_node	*nd; /* 设备树节点指针，指向 /gpioled 节点              */
	int led_gpio;			/* ★ LED 所使用的 GPIO 编号（由 of_get_named_gpio 获取）
	                         *   这是本驱动与 04_dtsled 的最大区别：
	                         *   不再需要知道具体的寄存器地址，只需一个 GPIO 编号 */
};

struct gpioled_dev gpioled;	/* 定义全局的 LED 设备结构体实例 */

/* ===========================================================================
 *                    文件操作函数实现
 * ===========================================================================
 */

/*
 * @description		: 打开设备
 * @param - inode 	: 传递给驱动的inode
 * @param - filp 	: 设备文件，file结构体有个叫做private_data的成员变量
 * 				      一般在open的时候将private_data指向设备结构体。
 * @return 			: 0 成功;其他 失败
 *
 * 【设计说明】
 * 将设备结构体指针存入 filp->private_data，这样在后续的 read/write/release 中
 * 可以通过 filp->private_data 取回设备结构体，避免使用全局变量。
 * 这是 Linux 驱动开发的标准做法。
 */
static int led_open(struct inode *inode, struct file *filp)
{
	filp->private_data = &gpioled; /* 设置私有数据，使后续操作能获取设备信息 */
	return 0;
}

/*
 * @description		: 从设备读取数据 
 * @param - filp 	: 要打开的设备文件(文件描述符)
 * @param - buf 	: 返回给用户空间的数据缓冲区
 * @param - cnt 	: 要读取的数据长度
 * @param - offt 	: 相对于文件首地址的偏移
 * @return 			: 读取的字节数，如果为负值，表示读取失败
 *
 * 【设计说明】
 * 本驱动为 LED 输出设备，不需要读取操作，因此直接返回 0。
 * 如果需要读取 LED 当前状态，可以在此使用 gpio_get_value() 并
 * 通过 copy_to_user() 返回给用户空间。
 */
static ssize_t led_read(struct file *filp, char __user *buf, size_t cnt, loff_t *offt)
{
	return 0;
}

/*
 * @description		: 向设备写数据（控制 LED 开关的核心函数）
 * @param - filp 	: 设备文件，表示打开的文件描述符
 * @param - buf 	: 要写给设备写入的数据（来自用户空间）
 * @param - cnt 	: 要写入的数据长度
 * @param - offt 	: 相对于文件首地址的偏移
 * @return 			: 写入的字节数，如果为负值，表示写入失败
 *
 * 【核心逻辑】
 * 1. 使用 copy_from_user() 从用户空间安全地拷贝 1 字节数据到内核缓冲区
 * 2. 根据收到的值（LEDON=1 或 LEDOFF=0）调用 gpio_set_value() 控制 LED
 *
 * 【硬件逻辑】
 * LED 是低电平点亮（active-low），因此：
 *   - LEDON  (1) → gpio_set_value(gpio, 0) → 输出低电平 → LED 亮
 *   - LEDOFF (0) → gpio_set_value(gpio, 1) → 输出高电平 → LED 灭
 *
 * 【对比 04_dtsled】
 * 04_dtsled 中需要先 readl() 读取 GPIO_DR 寄存器值，再用位操作修改特定位，
 * 最后 writel() 写回。而这里只需一行 gpio_set_value() 即可，代码大幅简化。
 */
static ssize_t led_write(struct file *filp, const char __user *buf, size_t cnt, loff_t *offt)
{
	int retvalue;
	unsigned char databuf[1];       /* 接收用户数据的缓冲区（只需 1 字节） */
	unsigned char ledstat;
	struct gpioled_dev *dev = filp->private_data;  /* 从私有数据中取回设备结构体 */

	/* 从用户空间拷贝数据到内核空间
	 * copy_from_user 返回未成功拷贝的字节数，0 表示全部成功 */
	retvalue = copy_from_user(databuf, buf, cnt);
	if(retvalue < 0) {
		printk("kernel write failed!\r\n");
		return -EFAULT;
	}

	ledstat = databuf[0];		/* 获取用户传入的 LED 状态值 (0 或 1) */

	if(ledstat == LEDON) {	
		gpio_set_value(dev->led_gpio, 0);	/* 输出低电平 → 打开 LED 灯 */
	} else if(ledstat == LEDOFF) {
		gpio_set_value(dev->led_gpio, 1);	/* 输出高电平 → 关闭 LED 灯 */
	}
	return 0;
}

/*
 * @description		: 关闭/释放设备
 * @param - filp 	: 要关闭的设备文件(文件描述符)
 * @return 			: 0 成功;其他 失败
 *
 * 【设计说明】
 * 本驱动的 release 不需要特殊清理操作。
 * 如果驱动中使用了 gpio_request() 申请 GPIO，通常应在此处调用
 * gpio_free() 释放。但本例中 GPIO 的申请和释放在 init/exit 中处理。
 */
static int led_release(struct inode *inode, struct file *filp)
{
	return 0;
}

/* ===========================================================================
 *                    file_operations 结构体
 * ===========================================================================
 *
 * 将上面实现的 open/read/write/release 函数绑定到文件操作结构体中。
 * 当用户空间对 /dev/gpioled 进行 open/read/write/close 系统调用时，
 * VFS 会通过此结构体找到对应的驱动函数并调用。
 */
static struct file_operations gpioled_fops = {
	.owner = THIS_MODULE,       /* 表明此 fops 属于本模块，防止模块在使用时被卸载 */
	.open = led_open,           /* 对应用户空间的 open() 系统调用 */
	.read = led_read,           /* 对应用户空间的 read() 系统调用 */
	.write = led_write,         /* 对应用户空间的 write() 系统调用 */
	.release = 	led_release,    /* 对应用户空间的 close() 系统调用 */
};

/* ===========================================================================
 *                    驱动入口函数 (模块加载时执行)
 * ===========================================================================
 *
 * 整体流程分为两大步骤：
 *   第一步：GPIO 初始化（从设备树获取 GPIO 信息并配置）
 *   第二步：字符设备注册（创建设备号、cdev、class、device）
 *
 * 【与 04_dtsled 的对比】
 * 04_dtsled 的初始化需要：
 *   1. of_find_node_by_path() 获取节点
 *   2. of_iomap() 映射 5 组寄存器地址
 *   3. readl/writel 手动配置时钟、引脚复用、电气属性、GPIO方向、GPIO输出
 *
 * 本驱动只需要：
 *   1. of_find_node_by_path() 获取节点
 *   2. of_get_named_gpio() 获取 GPIO 编号
 *   3. gpio_direction_output() 一行代码完成方向和初始电平设置
 *
 * 引脚复用(pinmux)和电气属性(pad config)由 pinctrl 子系统在设备树匹配时自动完成。
 */
static int __init led_init(void)
{
	int ret = 0;

	/* =====================================================================
	 * 第一步：设置 LED 所使用的 GPIO
	 * ===================================================================== */

	/* 步骤 1.1：通过路径在设备树中查找 /gpioled 节点
	 * 设备树中需要有如下节点定义：
	 *   gpioled {
	 *       compatible = "atkalpha-gpioled";
	 *       pinctrl-names = "default";
	 *       pinctrl-0 = <&pinctrl_led>;       // 引用 pinctrl 子节点
	 *       led-gpio = <&gpio1 3 GPIO_ACTIVE_LOW>;  // GPIO1_IO03，低电平有效
	 *       status = "okay";
	 *   };
	 */
	gpioled.nd = of_find_node_by_path("/gpioled");
	if(gpioled.nd == NULL) {
		printk("gpioled node not find!\r\n");
		return -EINVAL;
	} else {
		printk("gpioled node find!\r\n");
	}

	/* 步骤 1.2：从设备树节点中获取 "led-gpio" 属性，解析出 GPIO 编号
	 * of_get_named_gpio() 会解析 led-gpio = <&gpio1 3 GPIO_ACTIVE_LOW>，
	 * 返回该 GPIO 在 Linux GPIO 子系统中的全局编号。
	 * 参数 0 表示获取该属性中的第 0 个 GPIO（因为只有一个）。
	 *
	 * 【底层原理】
	 * 该函数会查找 gpio1 控制器，加上偏移 3，计算出全局 GPIO 编号。
	 * 例如，如果 gpio1 的基地址编号为 0，则返回 3（即 GPIO1_IO03）。
	 */
	gpioled.led_gpio = of_get_named_gpio(gpioled.nd, "led-gpio", 0);
	if(gpioled.led_gpio < 0) {
		printk("can't get led-gpio");
		return -EINVAL;
	}
	printk("led-gpio num = %d\r\n", gpioled.led_gpio);

	/* 步骤 1.3：设置 GPIO 方向为输出，初始电平为高（LED 灭）
	 * gpio_direction_output() 内部会：
	 *   1. 调用 gpio_request() 申请 GPIO（如果尚未申请）
	 *   2. 配置 GPIO 方向寄存器（GPIO_GDIR）为输出
	 *   3. 设置 GPIO 数据寄存器（GPIO_DR）为指定电平（这里是 1 = 高电平 = LED 灭）
	 *
	 * 【对比 04_dtsled】
	 * 04_dtsled 中同样的操作需要分别操作 CCM_CCGR1(时钟)、
	 * SW_MUX_GPIO1_IO03(引脚复用)、SW_PAD_GPIO1_IO03(电气属性)、
	 * GPIO1_GDIR(方向)、GPIO1_DR(数据) 共 5 个寄存器。
	 */
	ret = gpio_direction_output(gpioled.led_gpio, 1);
	if(ret < 0) {
		printk("can't set gpio!\r\n");
	}

	/* =====================================================================
	 * 第二步：注册字符设备驱动
	 * （此部分与 04_dtsled 完全相同，是字符设备驱动的标准流程）
	 * ===================================================================== */

	/* 步骤 2.1：创建设备号
	 * 如果 major 已经预设（非 0），则使用 register_chrdev_region() 静态注册；
	 * 否则使用 alloc_chrdev_region() 让内核动态分配一个可用的设备号。
	 * 由于 gpioled 是全局变量，major 默认初始化为 0，因此走动态分配路径。
	 */
	if (gpioled.major) {		/*  定义了设备号 */
		gpioled.devid = MKDEV(gpioled.major, 0);
		register_chrdev_region(gpioled.devid, GPIOLED_CNT, GPIOLED_NAME);
	} else {						/* 没有定义设备号 */
		alloc_chrdev_region(&gpioled.devid, 0, GPIOLED_CNT, GPIOLED_NAME);	/* 申请设备号 */
		gpioled.major = MAJOR(gpioled.devid);	/* 获取分配号的主设备号 */
		gpioled.minor = MINOR(gpioled.devid);	/* 获取分配号的次设备号 */
	}
	printk("gpioled major=%d,minor=%d\r\n",gpioled.major, gpioled.minor);	
	
	/* 步骤 2.2：初始化 cdev 结构体，绑定 file_operations */
	gpioled.cdev.owner = THIS_MODULE;
	cdev_init(&gpioled.cdev, &gpioled_fops);
	
	/* 步骤 2.3：将 cdev 添加到内核，使设备"活起来"
	 * 从此刻起，内核就知道这个字符设备的存在了。 */
	cdev_add(&gpioled.cdev, gpioled.devid, GPIOLED_CNT);

	/* 步骤 2.4：创建设备类
	 * class_create 会在 /sys/class/ 下创建 gpioled 目录。
	 * 这是 udev/mdev 自动在 /dev 下创建设备节点的前提条件。 */
	gpioled.class = class_create(THIS_MODULE, GPIOLED_NAME);
	if (IS_ERR(gpioled.class)) {
		return PTR_ERR(gpioled.class);
	}

	/* 步骤 2.5：创建设备
	 * device_create 会在 /sys/class/gpioled/ 下创建设备信息，
	 * udev/mdev 据此自动在 /dev/ 下创建 gpioled 设备节点文件。
	 * 用户空间程序可以通过 /dev/gpioled 来访问此设备。 */
	gpioled.device = device_create(gpioled.class, NULL, gpioled.devid, NULL, GPIOLED_NAME);
	if (IS_ERR(gpioled.device)) {
		return PTR_ERR(gpioled.device);
	}
	return 0;
}

/* ===========================================================================
 *                    驱动出口函数 (模块卸载时执行)
 * ===========================================================================
 *
 * 按照"先创建后销毁"的逆序原则清理资源：
 *   1. 删除 cdev（从内核注销字符设备）
 *   2. 注销设备号
 *   3. 销毁设备节点（/dev/gpioled 消失）
 *   4. 销毁设备类（/sys/class/gpioled 消失）
 *
 * 注意：此处没有调用 gpio_free() 释放 GPIO，实际项目中建议加上。
 */
static void __exit led_exit(void)
{
	/* 注销字符设备驱动 */
	cdev_del(&gpioled.cdev);/*  删除cdev */
	unregister_chrdev_region(gpioled.devid, GPIOLED_CNT); /* 注销设备号 */

	device_destroy(gpioled.class, gpioled.devid);  /* 销毁设备 (/dev/gpioled) */
	class_destroy(gpioled.class);                  /* 销毁类 (/sys/class/gpioled) */
}

/* ===========================================================================
 *                    模块信息声明
 * ===========================================================================
 *
 * module_init / module_exit：指定模块的入口和出口函数
 *   - insmod gpioled.ko 时调用 led_init()
 *   - rmmod gpioled 时调用 led_exit()
 *
 * MODULE_LICENSE("GPL")：声明模块使用 GPL 协议，这是使用内核导出符号的必要条件
 * MODULE_AUTHOR：声明模块作者信息
 */
module_init(led_init);
module_exit(led_exit);
MODULE_LICENSE("GPL");
MODULE_AUTHOR("zuozhongkai");
