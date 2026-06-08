/*
 * ============================================================================
 * 【21_iic —— Linux I2C 总线设备驱动实验】
 * ============================================================================
 *
 * 一、Linux I2C 子系统架构
 * ──────────────────────
 *   在 Linux 内核中，I2C 驱动被拆分为三个核心组成部分：
 *   1) 【I2C 核心 (I2C Core)】：提供了 I2C 总线驱动和设备驱动的注册、注销方法，以及 I2C 通信方法
 *                              （如 `i2c_transfer` 等）与平台无关的通用接口。
 *   2) 【I2C 适配器驱动 (I2C Adapter Driver)】：即 I2C 控制器（Master）驱动。负责操作具体的 SoC 内部
 *                              I2C 外设寄存器，产生 Start/Stop/ACK 等物理信号。这一层通常由芯片厂商（如 NXP）写好。
 *   3) 🔑 【I2C 设备驱动 (I2C Device Driver)】：即针对特定外设（如 AP3216C 传感器）的驱动。也就是本文件所实现的！
 *
 * 二、设备树节点与 I2C 设备匹配
 * ──────────────────────────
 *   在 I.MX6ULL 的设备树（imx6ull-alientek-alpha.dts）中，AP3216C 挂在 I2C1 控制器下：
 *   ```dts
 *   &i2c1 {
 *       clock-frequency = <100000>;
 *       status = "okay";
 *       ap3216c@1e {
 *           compatible = "alientek,ap3216c"; // 🔑 匹配标识！
 *           reg = <0x1e>;                    // 🔑 AP3216C 的 I2C 从机设备地址 (7位)
 *       };
 *   };
 *   ```
 *   系统启动后，内核解析设备树，会为该节点实例化一个 `struct i2c_client` 结构体。
 *   当本驱动（struct i2c_driver）加载时，总线通过 `compatible` 属性匹配上设备，调用 `.probe()`。
 *
 * 三、如何通过 I2C 传输数据（i2c_transfer）？
 * ──────────────────────────────────────
 *   在驱动中我们不需要，也绝不应该去直接配置 SoC 的 I2C 寄存器。我们使用内核提供的 **`i2c_transfer`** 函数：
 *   `int i2c_transfer(struct i2c_adapter *adap, struct i2c_msg *msgs, int num)`
 *   
 *   它通过发送消息数组 `struct i2c_msg` 来与设备通信。
 *   1) 🔑 【读寄存器流程】：需要发送 2 个消息（msgs）
 *      · msgs[0]：写操作，发送要读取的“寄存器地址”。（flags = 0）
 *      · msgs[1]：读操作，启动重复开始信号（Repeat Start），读取“寄存器数据”。（flags = I2C_M_RD）
 *   2) 🔑 【写寄存器流程】：只需发送 1 个消息
 *      · msgs[0]：写操作，发送一个数据缓冲区，首字节是“寄存器地址”，后续字节是“待写入的数据”。
 *
 * 四、AP3216C 传感器解析
 * ────────────────────
 *   AP3216C 是集成环境光（ALS）、红外光（IR）和接近传感器（PS）三合一传感器。
 *   · 传感器输出数据均为低位在前、高位在后，我们需要通过位操作将两字节组合。
 *   · ⚠️ 注意：数据中包含溢出/无效标志位（如 IR_OF、PS_OF），在组合前需进行校验。
 *   · ⚠️ 特殊返回值：本实验的 `ap3216c_read` 接口在读取成功时返回 `0`（传统字符驱动一般返回读取的字节数），
 *                  这是为了配合测试 App 的 `if(ret == 0)` 判断逻辑，初学者阅读时请注意此设计。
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
#include <linux/i2c.h> /* 🔑 引入 Linux I2C 核心头文件 */
#include <asm/mach/map.h>
#include <asm/uaccess.h>
#include <asm/io.h>
#include "ap3216creg.h"

/***************************************************************
Copyright © ALIENTEK Co., Ltd. 1998-2029. All rights reserved.
文件名		: ap3216c.c
作者	  	: 左忠凯
版本	   	: V1.0
描述	   	: AP3216C I2C 字符设备驱动程序
其他	   	: 无
论坛 	   	: www.openedv.com
日志	   	: 初版V1.0 2019/9/2 左忠凯创建
***************************************************************/

#define AP3216C_CNT		1
#define AP3216C_NAME	"ap3216c"

/* ap3216c设备结构体 */
struct ap3216c_dev {
	dev_t devid;					/* 设备号 */
	struct cdev cdev;				/* cdev 字符设备结构 */
	struct class *class;			/* 类 */
	struct device *device;			/* 设备 */
	struct device_node	*nd;		/* 设备节点 */
	int major;						/* 主设备号 */
	void *private_data;				/* 私有数据（🔑 存放匹配到的 struct i2c_client 指针） */
	unsigned short ir, als, ps;		/* 三个传感器的最新原始数值 */
};

static struct ap3216c_dev ap3216cdev;

/*
 * @description	: 从 ap3216c 读取多个寄存器数据
 * @param - dev	: ap3216c 设备结构体指针
 * @param - reg	: 要读取的起始寄存器地址
 * @param - val	: 保存读取出数据的缓冲区指针
 * @param - len	: 要读取的数据长度
 * @return 		: 0 成功; 其他负数 失败
 */
static int ap3216c_read_regs(struct ap3216c_dev *dev, u8 reg, void *val, int len)
{
	int ret;
	struct i2c_msg msg[2];
	/* 从私有数据中提取当前绑定的 i2c_client 指针 */
	struct i2c_client *client = (struct i2c_client *)dev->private_data;

	/* 🔑 msg[0]：向从机写入要读取的寄存器首地址 */
	msg[0].addr = client->addr;			/* 从机设备地址 (0x1E) */
	msg[0].flags = 0;					/* 0 代表写操作 */
	msg[0].buf = &reg;					/* 要写入的寄存器地址值 */
	msg[0].len = 1;						/* 地址长度为 1 字节 */

	/* 🔑 msg[1]：从从机中读取指定长度的数据 */
	msg[1].addr = client->addr;			/* 从机设备地址 */
	msg[1].flags = I2C_M_RD;			/* 🔑 I2C_M_RD 代表读操作 */
	msg[1].buf = val;					/* 读取数据的存放缓冲区 */
	msg[1].len = len;					/* 期望读取的数据长度 */

	/* 🔑 通过 i2c_transfer 执行这一组消息事务。它会以原子方式执行：
	 *    START -> 写设备地址+写方向 -> 写寄存器地址 -> RESTART -> 写设备地址+读方向 -> 读 len 字节 -> STOP
	 */
	ret = i2c_transfer(client->adapter, msg, 2);
	if(ret == 2) {
		ret = 0; /* 成功执行了 2 个 msgs */
	} else {
		printk("i2c rd failed=%d reg=%02x len=%d\n", ret, reg, len);
		ret = -EREMOTEIO;
	}
	return ret;
}

/*
 * @description	: 向 ap3216c 多个寄存器写入数据
 * @param - dev	: ap3216c 设备
 * @param - reg	: 要写入的起始寄存器地址
 * @param - buf	: 待写入的数据缓冲区
 * @param - len	: 待写入的数据长度
 * @return 	  	: 成功执行的消息数 (1)，否则为负值
 */
static s32 ap3216c_write_regs(struct ap3216c_dev *dev, u8 reg, u8 *buf, u8 len)
{
	u8 b[256];
	struct i2c_msg msg;
	struct i2c_client *client = (struct i2c_client *)dev->private_data;
	
	/* 🔑 写数据消息包格式：[寄存器地址][数据0][数据1]... */
	b[0] = reg;					/* 第一个字节存放目标寄存器地址 */
	memcpy(&b[1], buf, len);	/* 将数据拷贝到寄存器地址之后 */
		
	msg.addr = client->addr;	/* 从机地址 */
	msg.flags = 0;				/* 0 代表写操作 */
	msg.buf = b;				/* 数据缓冲区 */
	msg.len = len + 1;			/* 总传输长度 = 寄存器地址(1) + 数据长度(len) */

	/* 🔑 发送写操作消息，包含 1 个 msg */
	return i2c_transfer(client->adapter, &msg, 1);
}

/*
 * @description	: 读取 ap3216c 单个寄存器值
 * @param - dev	: ap3216c 设备
 * @param - reg	: 要读取的寄存器地址
 * @return 	  	: 读取到的寄存器数据值
 */
static unsigned char ap3216c_read_reg(struct ap3216c_dev *dev, u8 reg)
{
	u8 data = 0;
	ap3216c_read_regs(dev, reg, &data, 1);
	return data;

#if 0
	/* 💡 提示：如果硬件和控制器支持 SMBus 协议，也可以直接调用内核封装的 SMBus API，
	 *    例如 `i2c_smbus_read_byte_data`，它内部会自动打包成标准读事务。
	 */
	struct i2c_client *client = (struct i2c_client *)dev->private_data;
	return i2c_smbus_read_byte_data(client, reg);
#endif
}

/*
 * @description	: 向 ap3216c 单个寄存器写入值
 * @param - dev	: ap3216c 设备
 * @param - reg	: 目标寄存器地址
 * @param - data: 待写入的字节值
 */
static void ap3216c_write_reg(struct ap3216c_dev *dev, u8 reg, u8 data)
{
	u8 buf = data;
	ap3216c_write_regs(dev, reg, &buf, 1);
}

/*
 * @description	: 读取 AP3216C 的传感器原始数据（包括 ALS, PS 和 IR）
 *
 * ⚠️ 注意事项：
 *   AP3216C 各传感器的转换需要时间。如果同时使能 ALS、PS 和 IR，
 *   两次读取的时间间隔最好大于 112.5ms（根据芯片手册转换周期确定），否则读出数据可能是未更新的历史值。
 *
 * @param - dev	: ap3216c 设备结构体指针
 */
void ap3216c_readdata(struct ap3216c_dev *dev)
{
	unsigned char i = 0;
	unsigned char buf[6];
	
	/* 🔑 一次性连续读取 6 个寄存器的数据，起始地址为 0x0A (AP3216C_IRDATALOW)
	 * 对应寄存器依次为：
	 *   0x0A: IRDATALOW,  0x0B: IRDATAHIGH (IR 传感器)
	 *   0x0C: ALSDATALOW, 0x0D: ALSDATAHIGH (ALS 传感器)
	 *   0x0E: PSDATALOW,  0x0F: PSDATAHIGH (PS 接近传感器)
	 */
	for(i = 0; i < 6; i++)	
	{
		buf[i] = ap3216c_read_reg(dev, AP3216C_IRDATALOW + i);	
	}

	/* 1. 解析 IR (红外) 传感器数据
	 *    · buf[0] 的 Bit 7 是 IR_OF (溢出标志位)。若为 1，说明光照强度超过量程，数据无效。
	 *    · 数据为 10 位有效值：低 2 位存于 buf[0] 的 Bit 0-1；高 8 位存于 buf[1]。
	 */
	if(buf[0] & 0X80) 	
		dev->ir = 0; /* 溢出，数据无效 */
	else 				
		dev->ir = ((unsigned short)buf[1] << 2) | (buf[0] & 0X03); 			
	
	/* 2. 解析 ALS (环境光强) 传感器数据
	 *    · 数据为 16 位有效值：低 8 位为 buf[2]；高 8 位为 buf[3]。直接组合。
	 */
	dev->als = ((unsigned short)buf[3] << 8) | buf[2];	
	
	/* 3. 解析 PS (接近度) 传感器数据
	 *    · buf[4] 的 Bit 6 是 PS_OF (溢出标志位)。若为 1，数据无效。
	 *    · 数据为 10 位有效值：低 4 位存于 buf[4] 的 Bit 0-3；高 6 位存于 buf[5] 的 Bit 0-5。
	 */
	if(buf[4] & 0x40)	
		dev->ps = 0; /* 溢出，数据无效 */
	else 				
		dev->ps = ((unsigned short)(buf[5] & 0X3F) << 4) | (buf[4] & 0X0F); 
}

/*
 * @description		: 打开设备，并在每次打开时初始化 AP3216C 传感器
 * @param - inode 	:  inode 指针
 * @param - filp 	: 文件结构体
 * @return 			: 0 成功
 */
static int ap3216c_open(struct inode *inode, struct file *filp)
{
	filp->private_data = &ap3216cdev;

	/* 🔑 初始化 AP3216C 传感器芯片 */
	ap3216c_write_reg(&ap3216cdev, AP3216C_SYSTEMCONG, 0x04);		/* 写入 0x04：软件复位芯片 */
	mdelay(50);														/* 复位稳定，手册要求最少 10ms */
	ap3216c_write_reg(&ap3216cdev, AP3216C_SYSTEMCONG, 0X03);		/* 写入 0x03：开启 ALS, PS+IR 传感器模式 */
	return 0;
}

/*
 * @description		: 从设备中读取传感器数据
 * @param - filp 	: 设备文件描述符
 * @param - buf 	: 用户空间的数据接收缓冲区
 * @param - cnt 	: 期望读取的字节数
 * @param - off 	: 偏移量
 * 
 * ⚠️ 返回值特别说明：
 *   本函数在将数据拷贝到用户空间后，硬编码返回了 0。
 *   这对应了测试 App 中的读取成功判断：`if(ret == 0) { ... }`。
 *   在标准生产驱动中，应该返回成功拷贝的字节数（如 sizeof(data) = 6）。
 * 
 * @return 			: 固定返回 0
 */
static ssize_t ap3216c_read(struct file *filp, char __user *buf, size_t cnt, loff_t *off)
{
	short data[3];
	long err = 0;

	struct ap3216c_dev *dev = (struct ap3216c_dev *)filp->private_data;
	
	/* 读取最新传感器数据并更新到设备结构体 */
	ap3216c_readdata(dev);

	data[0] = dev->ir;
	data[1] = dev->als;
	data[2] = dev->ps;
	
	/* 拷贝数据到用户空间 (共 6 字节) */
	err = copy_to_user(buf, data, sizeof(data));
	return 0;
}

/*
 * @description		: 释放设备描述符
 * @return 			: 0 成功
 */
static int ap3216c_release(struct inode *inode, struct file *filp)
{
	return 0;
}

/* 设备文件操作接口集 */
static const struct file_operations ap3216c_ops = {
	.owner = THIS_MODULE,
	.open = ap3216c_open,
	.read = ap3216c_read,
	.release = ap3216c_release,
};

/* ===================== I2C 驱动 .probe 函数 =====================
 *
 * 🔑 核心任务：当 I2C 总线匹配上设备树节点与本驱动后执行。
 * 
 * 1. 注册传统字符设备（申请设备号、初始化注册 cdev、创建 class & device）。
 * 2. 🔑 保存传入的 `struct i2c_client` 到私有变量，以供后面的 I2C 读写操作直接使用。
 *
 * @param - client  : 指向匹配上的外设 I2C 客户端描述结构体
 * @param - id      : 传统匹配方式下的设备 ID 节点描述
 * @return          : 0 成功; 其他负值 失败
 */
static int ap3216c_probe(struct i2c_client *client, const struct i2c_device_id *id)
{
	/* 1、构建字符设备号 */
	if (ap3216cdev.major) {
		ap3216cdev.devid = MKDEV(ap3216cdev.major, 0);
		register_chrdev_region(ap3216cdev.devid, AP3216C_CNT, AP3216C_NAME);
	} else {
		alloc_chrdev_region(&ap3216cdev.devid, 0, AP3216C_CNT, AP3216C_NAME);
		ap3216cdev.major = MAJOR(ap3216cdev.devid);
	}

	/* 2、初始化并添加字符设备 cdev */
	cdev_init(&ap3216cdev.cdev, &ap3216c_ops);
	cdev_add(&ap3216cdev.cdev, ap3216cdev.devid, AP3216C_CNT);

	/* 3、创建设备类 */
	ap3216cdev.class = class_create(THIS_MODULE, AP3216C_NAME);
	if (IS_ERR(ap3216cdev.class)) {
		return PTR_ERR(ap3216cdev.class);
	}

	/* 4、自动创建 `/dev/ap3216c` 设备节点文件 */
	ap3216cdev.device = device_create(ap3216cdev.class, NULL, ap3216cdev.devid, NULL, AP3216C_NAME);
	if (IS_ERR(ap3216cdev.device)) {
		return PTR_ERR(ap3216cdev.device);
	}

	/* 5、🔑 核心：保存 i2c_client 指针 */
	ap3216cdev.private_data = client;

	printk("ap3216c client probed successfully!\r\n");
	return 0;
}

/* ===================== I2C 驱动 .remove 函数 ===================== */
static int ap3216c_remove(struct i2c_client *client)
{
	/* 1、删除字符设备 cdev */
	cdev_del(&ap3216cdev.cdev);
	unregister_chrdev_region(ap3216cdev.devid, AP3216C_CNT);

	/* 2、销毁类和设备节点文件 */
	device_destroy(ap3216cdev.class, ap3216cdev.devid);
	class_destroy(ap3216cdev.class);
	
	printk("ap3216c driver removed!\r\n");
	return 0;
}

/* 传统模式下的设备匹配 ID 列表
 * 在没有设备树的老版本内核中，I2C 框架根据这个表里面的名字进行匹配。
 */
static const struct i2c_device_id ap3216c_id[] = {
	{"alientek,ap3216c", 0},  
	{}
};

/* 设备树匹配列表
 * 🔑 现代内核匹配的主要途径。对应的 compatible 必须和设备树中完全相同。
 */
static const struct of_device_id ap3216c_of_match[] = {
	{ .compatible = "alientek,ap3216c" },
	{ /* Sentinel */ }
};

/* ===================== I2C 驱动结构体 =====================
 *
 * 🔑 核心结构体：struct i2c_driver
 */	
static struct i2c_driver ap3216c_driver = {
	.probe = ap3216c_probe,
	.remove = ap3216c_remove,
	.driver = {
			.owner = THIS_MODULE,
			.name = "ap3216c",
			.of_match_table = ap3216c_of_match, /* 设备树匹配表匹配支持 */
		   },
	.id_table = ap3216c_id,                     /* 传统 ID 匹配表绑定 */
};
		   
/* ===================== 驱动加载入口 ===================== */
static int __init ap3216c_init(void)
{
	/* 🔑 使用 I2C 子系统专用的驱动注册 API: i2c_add_driver */
	return i2c_add_driver(&ap3216c_driver);
}

/* ===================== 驱动注销出口 ===================== */
static void __exit ap3216c_exit(void)
{
	/* 🔑 使用 I2C 子系统的注销 API: i2c_del_driver */
	i2c_del_driver(&ap3216c_driver);
}

module_init(ap3216c_init);
module_exit(ap3216c_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("zuozhongkai");
