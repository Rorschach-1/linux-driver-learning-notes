/*
 * ============================================================================
 * 【22_spi —— Linux SPI 总线设备驱动实验】
 * ============================================================================
 *
 * 一、Linux SPI 子系统与 I2C 子系统对比
 * ─────────────────────────────────
 *   SPI（Serial Peripheral Interface）总线是一种高速、全双工、同步的通信总线。
 *   在 Linux 驱动框架中，SPI 子系统的设计与 I2C 子系统极度相似：
 *   · 控制器描述：struct spi_master（对应 I2C 中的 i2c_adapter）
 *   · 外设设备描述：struct spi_device（对应 I2C 中的 i2c_client）
 *   · 外设驱动描述：struct spi_driver（对应 I2C 中的 i2c_driver）
 *
 * 二、SPI 设备树节点
 * ────────────────
 *   在 I.MX6ULL 的设备树中，ICM20608 传感器挂载在 ECSPI3 控制器下：
 *   ```dts
 *   &ecspi3 {
 *       fsl,spi-num-chipselects = <1>;
 *       cs-gpios = <&gpio1 20 GPIO_ACTIVE_LOW>; // 片选引脚配置
 *       status = "okay";
 *       spidev: icm20608@0 {
 *           compatible = "alientek,icm20608"; // 🔑 匹配标识！
 *           spi-max-frequency = <8000000>;     // 最大 SPI 时钟频率 (8MHz)
 *           reg = <0>;                         // 片选通道号 (对应 cs-gpios 第 0 个)
 *       };
 *   };
 *   ```
 *   系统解析设备树后，会自动生成并注册对应的 `struct spi_device`。
 *
 * 三、SPI 事务的数据包传输机制（spi_transfer & spi_message）
 * ─────────────────────────────────────────────────────────
 *   SPI 通信是全双工的，每一次发送（TX）同时也会伴随一次接收（RX）。
 *   在 Linux 驱动中，数据的收发被组织为以下两个核心结构体：
 *   1) 🔑 **`struct spi_transfer`**：描述单次连续的传输块。
 *      包含：发送缓冲区指针 `tx_buf`、接收缓冲区指针 `rx_buf` 和传输总长度 `len`。
 *   2) **`struct spi_message`**：表示一次完整的 SPI 传输事务。
 *      它由一个或多个 `spi_transfer` 结构体通过链表组成队列。
 *      · 初始化：`spi_message_init(struct spi_message *m)`
 *      · 添加节点：`spi_message_add_tail(struct spi_transfer *t, struct spi_message *m)`
 *      · 同步执行：`spi_sync(struct spi_device *spi, struct spi_message *m)`
 *
 * 四、ICM20608 的 SPI 读写协议规范
 * ────────────────────────────────
 *   ICM20608 寄存器地址为 8 位，其 SPI 通信协议规定：
 *   1) 🔑 **读操作**：首字节发送的寄存器地址最高位（Bit 7）必须置 **1**（即 `reg | 0x80`）。
 *      · 因为读操作时第一个字节用于写地址，MISO 线回传 dummy 废数据；后续字节才是真实的寄存器数据。
 *      · 所以，读长度为 `len` 字节的数据时，`spi_transfer.len` 应设为 `len + 1`。
 *      · 真实的数据从接收缓冲区的第二个字节开始，即 `rxdata + 1` 处。
 *   2) 🔑 **写操作**：首字节发送的寄存器地址最高位（Bit 7）必须清 **0**（即 `reg & ~0x80`）。
 *      · 写操作只需单向发送 `[寄存器地址 & ~0x80, 数据0, 数据1...]`。
 *      · 传输长度同样为 `len + 1`。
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
#include <linux/i2c.h>
#include <linux/spi/spi.h> /* 🔑 引入 Linux SPI 核心头文件 */
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_gpio.h>
#include <linux/platform_device.h>
#include <asm/mach/map.h>
#include <asm/uaccess.h>
#include <asm/io.h>
#include "icm20608reg.h"

/***************************************************************
Copyright © ALIENTEK Co., Ltd. 1998-2029. All rights reserved.
文件名		: icm20608.c
作者	  	: 左忠凯
版本	   	: V1.0
描述	   	: ICM20608 SPI 字符设备驱动程序
其他	   	: 无
论坛 	   	: www.openedv.com
日志	   	: 初版V1.0 2019/9/2 左忠凯创建
***************************************************************/

#define ICM20608_CNT	1
#define ICM20608_NAME	"icm20608"

/* icm20608设备结构体 */
struct icm20608_dev {
	dev_t devid;				/* 设备号 */
	struct cdev cdev;			/* cdev 字符设备结构 */
	struct class *class;		/* 类 */
	struct device *device;		/* 设备 */
	struct device_node	*nd; 	/* 设备节点 */
	int major;					/* 主设备号 */
	void *private_data;			/* 私有数据（🔑 存放匹配到的 struct spi_device 指针） */
	signed int gyro_x_adc;		/* 陀螺仪 X 轴原始值 */
	signed int gyro_y_adc;		/* 陀螺仪 Y 轴原始值 */
	signed int gyro_z_adc;		/* 陀螺仪 Z 轴原始值 */
	signed int accel_x_adc;		/* 加速度计 X 轴原始值 */
	signed int accel_y_adc;		/* 加速度计 Y 轴原始值 */
	signed int accel_z_adc;		/* 加速度计 Z 轴原始值 */
	signed int temp_adc;		/* 温度原始值 */
};

static struct icm20608_dev icm20608dev;

/*
 * @description	: 从 icm20608 读取多个寄存器数据
 * @param - dev	: icm20608 设备
 * @param - reg	: 要读取的起始寄存器地址
 * @param - buf	: 保存读取出数据的缓冲区指针
 * @param - len	: 要读取的数据字节数
 * @return 		: 0 成功; 其他负数 失败
 */
static int icm20608_read_regs(struct icm20608_dev *dev, u8 reg, void *buf, int len)
{
	int ret = -1;
	unsigned char txdata[1];
	unsigned char * rxdata;
	struct spi_message m;
	struct spi_transfer *t;
	struct spi_device *spi = (struct spi_device *)dev->private_data;
    
	/* 申请单次 SPI 传输描述结构体的物理内存 */
	t = kzalloc(sizeof(struct spi_transfer), GFP_KERNEL);	
	if(!t) {
		return -ENOMEM;
	}

	/* 申请接收缓冲区内存，总长度为 len + 1（因为包含了第一个寄存器地址写周期） */
	rxdata = kzalloc(sizeof(char) * (len + 1), GFP_KERNEL);	
	if(!rxdata) {
		goto out1;
	}

	/* 🔑 ICM20608 SPI 读协议：寄存器地址最高位置 1 */
	txdata[0] = reg | 0x80;		
	t->tx_buf = txdata;			/* 发送的缓冲区指针 */
	t->rx_buf = rxdata;			/* 接收的缓冲区指针 */
	t->len = len + 1;			/* 总传输长度 = 地址字节(1) + 读取字节(len) */
	
	/* 🔑 初始化并打包 SPI 消息队列 */
	spi_message_init(&m);		
	spi_message_add_tail(t, &m);
	
	/* 🔑 执行同步 SPI 传输（在此函数中，SPI 控制器产生 CLK 并收发数据，当前进程挂起直到传输完毕） */
	ret = spi_sync(spi, &m);	
	if(ret) {
		goto out2;
	}
	
	/* 🔑 数据成功收回。由于第一个字节是发送寄存器地址时接收的废数据，真实的读出数据从 rxdata+1 开始 */
	memcpy(buf, rxdata + 1, len);  

out2:
	kfree(rxdata);					/* 释放动态申请的接收缓冲区 */
out1:	
	kfree(t);						/* 释放传输结构体 */
	
	return ret;
}

/*
 * @description	: 向 icm20608 多个寄存器写入数据
 * @param - dev	: icm20608 设备
 * @param - reg	: 要写入的起始寄存器地址
 * @param - buf	: 待写入数据的缓冲区指针
 * @param - len	: 待写入的数据字节数
 * @return 	  	: 0 成功; 其他负数 失败
 */
static s32 icm20608_write_regs(struct icm20608_dev *dev, u8 reg, u8 *buf, u8 len)
{
	int ret = -1;
	unsigned char *txdata;
	struct spi_message m;
	struct spi_transfer *t;
	struct spi_device *spi = (struct spi_device *)dev->private_data;
	
	t = kzalloc(sizeof(struct spi_transfer), GFP_KERNEL);	
	if(!t) {
		return -ENOMEM;
	}
	
	/* 申请写传输缓冲区：长度 = 寄存器地址(1) + 写入数据(len) */
	txdata = kzalloc(sizeof(char) + len, GFP_KERNEL);
	if(!txdata) {
		goto out1;
	}
	
	/* 🔑 ICM20608 SPI 写协议：寄存器地址最高位清 0 */
	*txdata = reg & ~0x80;	
	memcpy(txdata + 1, buf, len);	/* 紧随地址字节后复制待写入的内容 */
	
	t->tx_buf = txdata;			
	t->len = len + 1;			
	
	spi_message_init(&m);		
	spi_message_add_tail(t, &m);
	ret = spi_sync(spi, &m);	/* 同步写传输 */
	if(ret) {
		goto out2;
	}
	
out2:
	kfree(txdata);				
out1:
	kfree(t);					
	return ret;
}

/*
 * @description	: 读取 icm20608 单个寄存器值
 * @param - dev	: icm20608 设备
 * @param - reg	: 要读取的寄存器地址
 * @return 	  	: 读取到的寄存器数据
 */
static unsigned char icm20608_read_onereg(struct icm20608_dev *dev, u8 reg)
{
	u8 data = 0;
	icm20608_read_regs(dev, reg, &data, 1);
	return data;
}

/*
 * @description	: 向 icm20608 单个寄存器写入指定值
 * @param - dev	: icm20608 设备
 * @param - reg	: 目标寄存器地址
 * @param - value: 写入的数据值
 */	
static void icm20608_write_onereg(struct icm20608_dev *dev, u8 reg, u8 value)
{
	u8 buf = value;
	icm20608_write_regs(dev, reg, &buf, 1);
}

/*
 * @description	: 一次性读取 ICM20608 中所有的运动学数据
 *
 * 🔑 核心细节：
 *   加速计、温度和陀螺仪的寄存器地址是连续的（从 0x3B 到 0x48 共 14 字节）。
 *   通过一次大长度 SPI 传输连续读出所有数据，效率比分多次读取高得多。
 *   读回的 16 位 ADC 原始值采用高字节在前、低字节在后的 Big-Endian 格式，需要转换为系统的 signed short。
 */
void icm20608_readdata(struct icm20608_dev *dev)
{
	unsigned char data[14] = { 0 };
	
	/* 一次读出 14 个字节寄存器数据 */
	icm20608_read_regs(dev, ICM20_ACCEL_XOUT_H, data, 14);

	/* 组合加速度计 X、Y、Z 轴 ADC 值 (高字节在前，低字节在后) */
	dev->accel_x_adc = (signed short)((data[0] << 8) | data[1]); 
	dev->accel_y_adc = (signed short)((data[2] << 8) | data[3]); 
	dev->accel_z_adc = (signed short)((data[4] << 8) | data[5]); 
	
	/* 组合温度 ADC 值 */
	dev->temp_adc    = (signed short)((data[6] << 8) | data[7]); 
	
	/* 组合陀螺仪 X、Y、Z 轴 ADC 值 */
	dev->gyro_x_adc  = (signed short)((data[8] << 8) | data[9]); 
	dev->gyro_y_adc  = (signed short)((data[10] << 8) | data[11]);
	dev->gyro_z_adc  = (signed short)((data[12] << 8) | data[13]);
}

/*
 * @description		: 打开设备
 * @param - inode 	: inode
 * @param - filp 	: 文件结构
 * @return 			: 0 成功
 */
static int icm20608_open(struct inode *inode, struct file *filp)
{
	filp->private_data = &icm20608dev; /* 保存私有数据 */
	return 0;
}

/*
 * @description		: 从设备中读取数据
 * @param - filp 	: 文件描述符
 * @param - buf 	: 用户接收缓冲区
 * @param - cnt 	: 期望大小
 * @param - off 	: 偏移
 * 
 * ⚠️ 返回值特别说明：
 *   本函数在将数据拷贝到用户空间后，硬编码返回了 0。
 *   这对应了测试 App 中的读取成功判断：`if(ret == 0) { ... }`。
 *   在标准生产驱动中，应该返回成功拷贝的字节数（如 sizeof(data) = 28）。
 * 
 * @return 			: 0 成功
 */
static ssize_t icm20608_read(struct file *filp, char __user *buf, size_t cnt, loff_t *off)
{
	signed int data[7];
	long err = 0;
	struct icm20608_dev *dev = (struct icm20608_dev *)filp->private_data;

	/* 读取最新传感器 ADC 原始值 */
	icm20608_readdata(dev);
	
	data[0] = dev->gyro_x_adc;
	data[1] = dev->gyro_y_adc;
	data[2] = dev->gyro_z_adc;
	data[3] = dev->accel_x_adc;
	data[4] = dev->accel_y_adc;
	data[5] = dev->accel_z_adc;
	data[6] = dev->temp_adc;
	
	/* 拷贝到用户空间 (共 28 字节) */
	err = copy_to_user(buf, data, sizeof(data));
	return 0;
}

/*
 * @description		: 释放设备描述符
 * @return 			: 0 成功
 */
static int icm20608_release(struct inode *inode, struct file *filp)
{
	return 0;
}

/* 设备文件操作接口集 */
static const struct file_operations icm20608_ops = {
	.owner = THIS_MODULE,
	.open = icm20608_open,
	.read = icm20608_read,
	.release = icm20608_release,
};

/* ===================== ICM20608 内部寄存器初始化 ===================== */
void icm20608_reginit(void)
{
	u8 value = 0;
	
	/* 1. 复位 ICM20608 */
	icm20608_write_onereg(&icm20608dev, ICM20_PWR_MGMT_1, 0x80);
	mdelay(50);
	/* 2. 唤醒并选择时钟源为陀螺仪 PLL */
	icm20608_write_onereg(&icm20608dev, ICM20_PWR_MGMT_1, 0x01);
	mdelay(50);

	/* 3. 校验设备 ID */
	value = icm20608_read_onereg(&icm20608dev, ICM20_WHO_AM_I);
	printk("ICM20608 ID = %#X\r\n", value);	

	/* 4. 配置传感器参数 */
	icm20608_write_onereg(&icm20608dev, ICM20_SMPLRT_DIV, 0x00); 	/* 输出速率 = 内部采样率 (1KHz) */
	icm20608_write_onereg(&icm20608dev, ICM20_GYRO_CONFIG, 0x18); 	/* 陀螺仪量程配置为 ±2000 dps */
	icm20608_write_onereg(&icm20608dev, ICM20_ACCEL_CONFIG, 0x18); 	/* 加速度计量程配置为 ±16 G */
	icm20608_write_onereg(&icm20608dev, ICM20_CONFIG, 0x04); 		/* 陀螺仪低通滤波带宽 20Hz */
	icm20608_write_onereg(&icm20608dev, ICM20_ACCEL_CONFIG2, 0x04); /* 加速度计低通滤波带宽 21.2Hz */
	icm20608_write_onereg(&icm20608dev, ICM20_PWR_MGMT_2, 0x00); 	/* 开启加速度计和陀螺仪所有 6 个通道 */
	icm20608_write_onereg(&icm20608dev, ICM20_LP_MODE_CFG, 0x00); 	/* 禁用低功耗模式 */
	icm20608_write_onereg(&icm20608dev, ICM20_FIFO_EN, 0x00);		/* 禁用 FIFO 缓存 */
}

/* ===================== SPI 驱动 .probe 函数 =====================
 *
 * 🔑 核心任务：当 SPI 总线匹配上设备树节点与本驱动后执行。
 * 
 * 1. 注册传统字符设备。
 * 2. 🔑 配置并初始化 `struct spi_device`：设置 SPI 模式为 MODE0 (CPOL=0, CPHA=0)，并调用 `spi_setup` 生效。
 * 3. 保存 `spi_device` 指针到私有变量中，以供后续 SPI 通信使用。
 * 4. 调用寄存器初始化序列。
 *
 * @param - spi  	: 指向匹配上的 SPI 客户端设备描述结构体
 * @return          : 0 成功; 其他负数 失败
 */	
static int icm20608_probe(struct spi_device *spi)
{
	/* 1、构建字符设备号 */
	if (icm20608dev.major) {
		icm20608dev.devid = MKDEV(icm20608dev.major, 0);
		register_chrdev_region(icm20608dev.devid, ICM20608_CNT, ICM20608_NAME);
	} else {
		alloc_chrdev_region(&icm20608dev.devid, 0, ICM20608_CNT, ICM20608_NAME);
		icm20608dev.major = MAJOR(icm20608dev.devid);
	}

	/* 2、初始化并添加 cdev 字符设备 */
	cdev_init(&icm20608dev.cdev, &icm20608_ops);
	cdev_add(&icm20608dev.cdev, icm20608dev.devid, ICM20608_CNT);

	/* 3、创建类 */
	icm20608dev.class = class_create(THIS_MODULE, ICM20608_NAME);
	if (IS_ERR(icm20608dev.class)) {
		return PTR_ERR(icm20608dev.class);
	}

	/* 4、自动创建 `/dev/icm20608` 节点文件 */
	icm20608dev.device = device_create(icm20608dev.class, NULL, icm20608dev.devid, NULL, ICM20608_NAME);
	if (IS_ERR(icm20608dev.device)) {
		return PTR_ERR(icm20608dev.device);
	}

	/* 5、🔑 SPI 特性配置：模式配置为 MODE0 */
	spi->mode = SPI_MODE_0;	/* CPOL=0, CPHA=0 (串行时钟空闲为低电平，在第一个跳变沿采样) */
	spi_setup(spi);			/* 🔑 调用内核接口使 SPI 配置立即生效 */
	
	/* 保存当前绑定的 spi_device 指针 */
	icm20608dev.private_data = spi; 

	/* 6、初始化 ICM20608 芯片寄存器 */
	icm20608_reginit();		
	
	return 0;
}

/* ===================== SPI 驱动 .remove 函数 ===================== */
static int icm20608_remove(struct spi_device *spi)
{
	/* 1、注销字符设备 */
	cdev_del(&icm20608dev.cdev);
	unregister_chrdev_region(icm20608dev.devid, ICM20608_CNT);

	/* 2、销毁类和设备节点文件 */
	device_destroy(icm20608dev.class, icm20608dev.devid);
	class_destroy(icm20608dev.class);
	
	printk("icm20608 driver removed!\r\n");
	return 0;
}

/* 传统模式下的设备匹配 ID 列表 */
static const struct spi_device_id icm20608_id[] = {
	{"alientek,icm20608", 0},  
	{}
};

/* 设备树匹配列表
 * 🔑 兼容性字符串与设备树节点的 compatible 一致方可匹配。
 */
static const struct of_device_id icm20608_of_match[] = {
	{ .compatible = "alientek,icm20608" },
	{ /* Sentinel */ }
};

/* ===================== SPI 驱动结构体 =====================
 *
 * 🔑 核心结构体：struct spi_driver
 */	
static struct spi_driver icm20608_driver = {
	.probe = icm20608_probe,
	.remove = icm20608_remove,
	.driver = {
			.owner = THIS_MODULE,
			.name = "icm20608",
			.of_match_table = icm20608_of_match, /* 设备树匹配支持 */
		   },
	.id_table = icm20608_id,                     /* 传统匹配绑定 */
};
		   
/* ===================== 驱动加载入口 ===================== */
static int __init icm20608_init(void)
{
	/* 🔑 使用 SPI 子系统专用的驱动注册 API: spi_register_driver */
	return spi_register_driver(&icm20608_driver);
}

/* ===================== 驱动注销出口 ===================== */
static void __exit icm20608_exit(void)
{
	/* 🔑 使用 SPI 子系统的注销 API: spi_unregister_driver */
	spi_unregister_driver(&icm20608_driver);
}

module_init(icm20608_init);
module_exit(icm20608_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("zuozhongkai");
