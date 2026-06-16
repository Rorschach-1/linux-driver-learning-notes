/*
 * ============================================================================
 * 【26_regmap/spi/icm20608.c —— Linux Regmap API 框架（SPI总线应用）】
 * ============================================================================
 *
 * 一、Regmap 在 SPI 驱动中的应用特点
 * ──────────────────────────────────────
 *   在传统的 SPI 驱动中，读写寄存器需要通过构建 `struct spi_transfer` 和 `struct spi_message`
 *   来进行打包发送，或者直接使用封装好的 `spi_write_then_read` / `spi_write` 等。
 *   由于 SPI 的全双工特征，很多外设（如 ICM20608 传感器）的读写操作要求在发送寄存器地址时：
 *   - 将地址字节的最高位 (MSB) 置 1，表示接下来是**读**操作。
 *   - 将地址字节的最高位 (MSB) 置 0，表示接下来是**写**操作。
 *
 *   🔑 Regmap 是如何解决这个痛点的？
 *   - 我们只需要在配置结构体中声明 `regmap_config.read_flag_mask = 0x80;`。
 *   - 这样在调用 `regmap_read` 或 `regmap_bulk_read` 时，Regmap 内部会自动将寄存器地址与 `0x80` 进行按位或操作，
 *     驱动开发者无需在代码里到处手动追加 `reg | 0x80`，代码更加清爽，符合分层设计。
 *
 * 二、多字节连续读取 —— Regmap Bulk 读操作
 * ──────────────────────────────────────
 *   在传感器数据采集中，为了保证数据的一致性并提高总线传输效率，通常是一次性连续读出多个数据寄存器。
 *   例如 ICM20608 包含：加速度计 X/Y/Z (6字节)、温度 (2字节)、陀螺仪 X/Y/Z (6字节)，共计 14 字节连续的寄存器。
 *
 *   🔑 `regmap_bulk_read` 函数：
 *   - 语法：`regmap_bulk_read(regmap, start_reg, buf, count)`
 *   - 作用：一次性读取从 `start_reg` 开始的连续 `count` 个字节。
 *   - 机制：Regmap 会自动将其封装为单次 SPI 连续传输包（保持 CS 片选一直处于低电平拉低状态），
 *          大大减少了总线握手开销。
 *
 * 三、本例程的 Regmap SPI 初始化流程
 * ──────────────────────────────────────
 *   1. 在 `icm20608_probe` 中配置 `regmap_config.reg_bits = 8`、`val_bits = 8` 以及关键的 `read_flag_mask = 0x80`。
 *   2. 调用 `regmap_init_spi(spi, &config)` 初始化并生成 `struct regmap *` 实例。
 *   3. 使用 `regmap_read` 读取单字节（如 WHO_AM_I ID 寄存器）。
 *   4. 使用 `regmap_bulk_read` 连续读取 14 字节的传感器数值。
 *   5. 在 `remove` 时调用 `regmap_exit(regmap)`。
 *
 * ============================================================================
 */

#include <linux/spi/spi.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/init.h>
#include <linux/delay.h>
#include <linux/ide.h>
#include <linux/errno.h>
#include <linux/platform_device.h>
#include "icm20608reg.h"
#include <linux/gpio.h>
#include <linux/device.h>
#include <asm/uaccess.h>
#include <linux/cdev.h>
#include <linux/regmap.h>		/* 🔑 引入 Linux Regmap 框架头文件 */

#define ICM20608_CNT	1
#define ICM20608_NAME	"icm20608"

/* icm20608 设备结构体 */
struct icm20608_dev {
	struct spi_device *spi;		/* SPI 设备 */
	dev_t devid;				/* 设备号 */
	struct cdev cdev;			/* cdev 结构体 */
	struct class *class;		/* 类 */
	struct device *device;		/* 设备 */
	struct device_node	*nd; 	/* 设备树节点 */
	
	/* 传感器 ADC 原始数据 */
	signed int gyro_x_adc;		/* 陀螺仪X轴原始值 */
	signed int gyro_y_adc;		/* 陀螺仪Y轴原始值 */
	signed int gyro_z_adc;		/* 陀螺仪Z轴原始值 */
	signed int accel_x_adc;		/* 加速度计X轴原始值 */
	signed int accel_y_adc;		/* 加速度计Y轴原始值 */
	signed int accel_z_adc;		/* 加速度计Z轴原始值 */
	signed int temp_adc;		/* 温度原始值 */
	
	struct regmap *regmap;		/* 🔑 Regmap 结构体指针 */
	struct regmap_config regmap_config;	/* 🔑 Regmap 配置 */
};

/*
 * @description	: 🔑 通过 Regmap 读取 icm20608 指定寄存器值，读取一个寄存器
 * @param - dev:  icm20608设备
 * @param - reg:  要读取的寄存器地址
 * @return 	  :   读取到的寄存器值
 */
static unsigned char icm20608_read_onereg(struct icm20608_dev *dev, u8 reg)
{
	u8 ret;
	unsigned int data;

	/* 🔑 调用 regmap_read 进行单寄存器读取。
	 *    底层的 SPI 地址最高位置 1（读掩码 0x80）的工作已由 Regmap 自动代劳。 */
	ret = regmap_read(dev->regmap, reg, &data);
	return (u8)data;
}

/*
 * @description	: 🔑 通过 Regmap 向 icm20608 指定寄存器写入指定的值，写一个寄存器
 * @param - dev:  icm20608设备
 * @param - reg:  要写的寄存器
 * @param - value: 要写入的值
 * @return   :    无
 */	
static void icm20608_write_onereg(struct icm20608_dev *dev, u8 reg, u8 value)
{
	/* 🔑 调用 regmap_write 进行单寄存器写入 */
	regmap_write(dev->regmap, reg, value);
}

/*
 * @description	: 读取ICM20608的数据，读取原始数据，包括三轴陀螺仪、
 * 				: 三轴加速度计和内部温度。
 * @param - dev	: ICM20608设备
 * @return 		: 无。
 */
void icm20608_readdata(struct icm20608_dev *dev)
{
	u8 ret;
	unsigned char data[14];

	/* 🔑 调用 regmap_bulk_read 连续读取 14 字节的数据寄存器（从 ACCEL_XOUT_H 到 GYRO_ZOUT_L）
	 *    此函数一次性通过 SPI 连续读取获取全部寄存器值，防止多次 I/O 握手延迟 */
	ret = regmap_bulk_read(dev->regmap, ICM20_ACCEL_XOUT_H, data, 14);

	/* 拼装加速度计原始数据 (大端序高八位在前，低八位在后，强制转换为 16 位有符号整型) */
	dev->accel_x_adc = (signed short)((data[0] << 8) | data[1]); 
	dev->accel_y_adc = (signed short)((data[2] << 8) | data[3]); 
	dev->accel_z_adc = (signed short)((data[4] << 8) | data[5]); 
	
	/* 拼装温度原始数据 */
	dev->temp_adc    = (signed short)((data[6] << 8) | data[7]); 
	
	/* 拼装陀螺仪原始数据 */
	dev->gyro_x_adc  = (signed short)((data[8] << 8) | data[9]); 
	dev->gyro_y_adc  = (signed short)((data[10] << 8) | data[11]);
	dev->gyro_z_adc  = (signed short)((data[12] << 8) | data[13]);
}

/*
 * @description		: 打开设备
 * @param - inode 	: 传递给驱动的inode
 * @param - filp 	: 设备文件
 * @return 			: 0 成功
 */
static int icm20608_open(struct inode *inode, struct file *filp)
{
	return 0;
}

/*
 * @description		: 从设备读取数据 
 * @param - filp 	: 设备文件
 * @param - buf 	: 用户空间缓冲区
 * @param - cnt 	: 读取数据长度
 * @param - off 	: 相对于文件首的偏移
 * @return 			: 0 成功
 */
static ssize_t icm20608_read(struct file *filp, char __user *buf, size_t cnt, loff_t *off)
{
	signed int data[7];
	long err = 0;
	struct cdev *cdev = filp->f_path.dentry->d_inode->i_cdev;
	struct icm20608_dev *dev = container_of(cdev, struct icm20608_dev, cdev);
            
	/* 读取 ICM20608 传感器中的各轴 ADC 值 */
	icm20608_readdata(dev);
	
	data[0] = dev->gyro_x_adc;
	data[1] = dev->gyro_y_adc;
	data[2] = dev->gyro_z_adc;
	data[3] = dev->accel_x_adc;
	data[4] = dev->accel_y_adc;
	data[5] = dev->accel_z_adc;
	data[6] = dev->temp_adc;
	
	/* 复制给用户应用程序 */
	err = copy_to_user(buf, data, sizeof(data));
	return 0;
}

/*
 * @description		: 关闭/释放设备
 * @param - inode 	: 传递给驱动的inode
 * @param - filp 	: 设备文件
 * @return 			: 0 成功
 */
static int icm20608_release(struct inode *inode, struct file *filp)
{
	return 0;
}

/* icm20608 操作函数集 */
static const struct file_operations icm20608_ops = {
	.owner = THIS_MODULE,
	.open = icm20608_open,
	.read = icm20608_read,
	.release = icm20608_release,
};

/*
 * ICM20608内部寄存器初始化函数 
 * @param - dev : ICM20608设备指针
 * @return 	: 无
 */
void icm20608_reginit(struct icm20608_dev *dev)
{
	u8 value = 0;
	
	/* 复位 ICM20608 */
	icm20608_write_onereg(dev, ICM20_PWR_MGMT_1, 0x80);
	mdelay(50);
	/* 选取自动选择最佳时钟源 */
	icm20608_write_onereg(dev, ICM20_PWR_MGMT_1, 0x01);
	mdelay(50);

	/* 获取设备 WHO_AM_I ID 校验硬件是否在线 */
	value = icm20608_read_onereg(dev, ICM20_WHO_AM_I);
	printk("ICM20608 ID = %#X\r\n", value);	

	icm20608_write_onereg(dev, ICM20_SMPLRT_DIV, 0x00); 	/* 输出速率是内部采样率 */
	icm20608_write_onereg(dev, ICM20_GYRO_CONFIG, 0x18); 	/* 陀螺仪±2000dps满量程 */
	icm20608_write_onereg(dev, ICM20_ACCEL_CONFIG, 0x18); 	/* 加速度计±16G满量程 */
	icm20608_write_onereg(dev, ICM20_CONFIG, 0x04); 		/* 陀螺仪低通滤波DLPF带宽=20Hz */
	icm20608_write_onereg(dev, ICM20_ACCEL_CONFIG2, 0x04); 	/* 加速度计低通滤波带宽=21.2Hz */
	icm20608_write_onereg(dev, ICM20_PWR_MGMT_2, 0x00); 	/* 打开加速度计和陀螺仪所有 6 个轴 */
	icm20608_write_onereg(dev, ICM20_LP_MODE_CFG, 0x00); 	/* 关闭低功耗模式 */
	icm20608_write_onereg(dev, ICM20_FIFO_EN, 0x00);		/* 关闭内部 FIFO */
}

/*
 * @description     : spi驱动的probe函数，当驱动与设备匹配以后此函数就会执行
 * @param - spi  	: spi设备指针
 * @return 			: 0 成功；其他负值 失败
 */	
static int icm20608_probe(struct spi_device *spi)
{
	int ret;
	struct icm20608_dev *icm20608dev;
	
	/* 分配私有数据存储空间，使用内核设备资源管理器 devm_kzalloc */
	icm20608dev = devm_kzalloc(&spi->dev, sizeof(*icm20608dev), GFP_KERNEL);
	if(!icm20608dev)
		return -ENOMEM;

	/* 🔑 步骤 1：初始化 regmap_config 配置参数 */
	icm20608dev->regmap_config.reg_bits = 8;			/* ICM20608 寄存器物理地址长度为 8bit */
	icm20608dev->regmap_config.val_bits = 8;			/* 寄存器所代表的值的长度为 8bit */
	
	/* 🔑 步骤 2：读操作地址最高位置 1 掩码配置。
	 *    ICM20608 的 SPI 接口规定：读操作的寄存器地址最高位（Bit 7）必须为 1，
	 *    此处设置为 0x80 后，Regmap 会在所有读操作中自动对寄存器地址进行 (reg | 0x80) 处理 */
	icm20608dev->regmap_config.read_flag_mask = 0x80;  

	/* 🔑 步骤 3：初始化 SPI 接口对应的 Regmap */
	icm20608dev->regmap = regmap_init_spi(spi, &icm20608dev->regmap_config);
	if (IS_ERR(icm20608dev->regmap)) {
		return  PTR_ERR(icm20608dev->regmap);
	}	
		
	/* 注册字符设备驱动 */
	/* 1、创建设备号 */
	ret = alloc_chrdev_region(&icm20608dev->devid, 0, ICM20608_CNT, ICM20608_NAME);
	if(ret < 0) {
		pr_err("%s Couldn't alloc_chrdev_region, ret=%d\r\n", ICM20608_NAME, ret);
        goto del_regmap;
	}

	/* 2、初始化cdev */
	icm20608dev->cdev.owner = THIS_MODULE;
	cdev_init(&icm20608dev->cdev, &icm20608_ops);
	
	/* 3、添加一个cdev */
	ret = cdev_add(&icm20608dev->cdev, icm20608dev->devid, ICM20608_CNT);
	if(ret < 0) {
		goto del_unregister;
	}
	
	/* 4、创建类 */
	icm20608dev->class = class_create(THIS_MODULE, ICM20608_NAME);
	if (IS_ERR(icm20608dev->class)) {
		goto del_cdev;
	}

	/* 5、创建设备节点 */
	icm20608dev->device = device_create(icm20608dev->class, NULL, icm20608dev->devid, NULL, ICM20608_NAME);
	if (IS_ERR(icm20608dev->device)) {
		goto destroy_class;
	}
	icm20608dev->spi = spi;
	
	/* 初始化 spi_device */
	spi->mode = SPI_MODE_0;	/* MODE0：CPOL=0 (空闲低电平)，CPHA=0 (第一个边沿采样) */
	spi_setup(spi);
	
	/* 初始化ICM20608内部寄存器（写入配置） */
	icm20608_reginit(icm20608dev);	
	
	/* 将设备私有数据指针保存到 SPI device 结构体中 */
	spi_set_drvdata(spi, icm20608dev);

	return 0;

destroy_class:
	device_destroy(icm20608dev->class, icm20608dev->devid);
del_cdev:
	cdev_del(&icm20608dev->cdev);
del_unregister:
	unregister_chrdev_region(icm20608dev->devid, ICM20608_CNT);
del_regmap:
	/* 出错时释放并销毁 regmap 资源 */
	regmap_exit(icm20608dev->regmap);
	return -EIO;
}

/*
 * @description     : spi驱动的remove函数，移除spi驱动的时候此函数会执行
 * @param - spi 	: spi设备
 * @return          : 0 成功
 */
static int icm20608_remove(struct spi_device *spi)
{
	/* 从 SPI device 中获取保存的私有数据结构体 */
	struct icm20608_dev *icm20608dev = spi_get_drvdata(spi);

	/* 注销字符设备驱动 */
	/* 1、删除cdev */
	cdev_del(&icm20608dev->cdev);
	/* 2、注销设备号 */
	unregister_chrdev_region(icm20608dev->devid, ICM20608_CNT); 
	/* 3、注销设备 */
	device_destroy(icm20608dev->class, icm20608dev->devid);
	/* 4、注销类 */
	class_destroy(icm20608dev->class); 
	
	/* 🔑 5、注销并销毁 regmap 实例 */
	regmap_exit(icm20608dev->regmap);

	return 0;
}

/* 传统匹配方式ID列表 */
static const struct spi_device_id icm20608_id[] = {
	{"alientek,icm20608", 0},
	{}
};

/* 设备树匹配列表 */
static const struct of_device_id icm20608_of_match[] = {
	{ .compatible = "alientek,icm20608" },
	{ /* Sentinel */ }
};

/* SPI驱动结构体 */
static struct spi_driver icm20608_driver = {
	.probe = icm20608_probe,
	.remove = icm20608_remove,
	.driver = {
			.owner = THIS_MODULE,
		   	.name = "icm20608",
		   	.of_match_table = icm20608_of_match,
		   },
	.id_table = icm20608_id,
};

/*
 * @description	: 驱动入口函数
 * @param 		: 无
 * @return 		: 0 成功；其他负值 失败
 */
static int __init icm20608_init(void)
{
	/* 注册 SPI 驱动 */
	return spi_register_driver(&icm20608_driver);
}

/*
 * @description	: 驱动出口函数
 * @param 		: 无
 * @return 		: 无
 */
static void __exit icm20608_exit(void)
{
	/* 注销 SPI 驱动 */
	spi_unregister_driver(&icm20608_driver);
}

module_init(icm20608_init);
module_exit(icm20608_exit);
MODULE_LICENSE("GPL");
MODULE_AUTHOR("ALIENTEK");
MODULE_INFO(intree, "Y");
