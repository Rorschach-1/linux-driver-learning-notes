/*
 * ============================================================================
 * 【27_iio/iic/ap3216c.c —— Linux IIO 子系统驱动实验（直接模式）】
 * ============================================================================
 *
 * 一、什么是 IIO 子系统？
 * ──────────────────────────────────────
 *   IIO (Industrial I/O) 是 Linux 内核专为 ADC、DAC、传感器（陀螺仪、加速度计、气压计、光敏等）
 *   设计的驱动框架。
 *   在传统的字符设备驱动中，我们通过自定义的 read/write 接口或 ioctl 向应用层传送传感器原始值，
 *   但这种做法缺乏统一的标准。IIO 子系统的核心价值在于：
 *   - 统一接口：自动在 `/sys/bus/iio/devices/iio:deviceX/` 目录下生成标准属性文件（如 `in_intensity_both_raw`），
 *     用户空间只需通过文件读写即可操作传感器，省去了为每个设备编写自定义应用软件的麻烦。
 *   - 强大的缓冲与触发机制：支持环形缓冲区 (Ring Buffer) 和硬件/软件触发器 (Trigger)，可实现传感器高频连续采集。
 *
 * 二、IIO 核心数据结构与流程
 * ──────────────────────────────────────
 *   1) 🔑 struct iio_dev (IIO 设备结构体)
 *      - 代表一个 IIO 物理设备实例。
 *      - 主要成员：
 *        - `modes`：设备工作模式，如 `INDIO_DIRECT_MODE` (直接读取 sysfs 文件模式)。
 *        - `channels`：通道规格数组，描述每个测得的数据通道。
 *        - `num_channels`：通道数量。
 *        - `info`：包含底层读取/写入硬件物理值的回调函数（如 `read_raw` / `write_raw`）。
 *      - 分配方法：`devm_iio_device_alloc`。
 *      - 注册/注销：`iio_device_register` / `iio_device_unregister`。
 *
 *   2) 🔑 struct iio_chan_spec (IIO 通道配置结构体)
 *      - 描述传感器的一个特定物理测量通道。例如本实验中，AP3216C 分别有：环境光(ALS)通道、接近(PS)通道和红外(IR)通道。
 *      - 主要成员：
 *        - `type`：通道测量类型，如 `IIO_INTENSITY` (光强)、`IIO_PROXIMITY` (接近度/距离)。
 *        - `address`：寄存器起始地址（方便在 `read_raw` 中获取）。
 *        - `info_mask_separate`：指定该通道独占的属性掩码。例如 `BIT(IIO_CHAN_INFO_RAW)` 表示生成 `_raw` 原始值文件；
 *          `BIT(IIO_CHAN_INFO_SCALE)` 表示生成 `_scale` 比例系数因子文件。
 *        - `scan_type`：缓冲模式下，通道数据在内存中的存储格式 (数据符号、真实位数、对齐大小、大小端)。
 *
 *   3) 🔑 read_raw 回调函数 (读取物理寄存器)
 *      - 当用户读取对应的 sysfs 文件（如 `cat in_intensity_both_raw`）时被调用。
 *      - 驱动在此函数中通过 I2C 接口读取传感器物理值，写入传出参数 `*val` 和 `*val2`。
 *      - 函数返回值决定了数据的格式：
 *        - `IIO_VAL_INT`：表示数据为普通整型，直接由 `*val` 传回。
 *        - `IIO_VAL_INT_PLUS_MICRO`：整型加微型小数，实际值 = `val + val2 / 1000000`。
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
#include <asm/mach/map.h>
#include <asm/uaccess.h>
#include <asm/io.h>
#include <linux/regmap.h>
#include <linux/iio/iio.h>			/* 🔑 IIO 核心头文件 */
#include <linux/iio/sysfs.h>		/* IIO sysfs 文件系统支持 */
#include <linux/iio/trigger_consumer.h>
#include <linux/iio/buffer.h>
#include <linux/iio/triggered_buffer.h>
#include <linux/unaligned/be_byteshift.h>
#include <linux/iio/trigger.h>
#include "ap3216creg.h"

#define AP3216C_NAME			"ap3216c"

/* 
 * AP3216C 扫描元素索引枚举
 */
enum inv_icm20608_scan {
	AP3216C_ALS,	/* 环境光 */
	AP3216C_PS,		/* 接近传感器 */
	AP3216C_IR,		/* 红外光 */
};

/* 
 * ap3216c 环境光传感器量程分辨率比例因子（已扩大 1000000 倍，即微量单位）
 * 量程依次为：0～20661，0～5162，0～1291，0～323 lux。
 */
static const int als_scale_ap3216c[] = {315000, 78800, 19700, 4900};

struct ap3216c_dev {
	struct i2c_client *client;			/* I2C 客户端 */
	struct regmap *regmap;				/* regmap */
	struct regmap_config regmap_config;	/* regmap 配置 */
	struct mutex lock;					/* 互斥锁，保护并发读写 */
	struct iio_trigger  *trig;			/* 触发器 */
};

/*
 * 🔑 AP3216C 通道配置数组
 * 描述了 1 路环境光 (ALS)、1 路距离传感器 (PS) 和 1 路红外光 (IR)。
 */
static const struct iio_chan_spec ap3216c_channels[] = {
	/* 1. 环境光 (ALS) 通道 */
	{
		.type = IIO_INTENSITY,					/* 通道类型：光强 */
		.modified = 1,							/* 启用修饰符 */
		.channel2 = IIO_MOD_LIGHT_BOTH,			/* 修饰符类型：可见光 + 红外光 */
		.address = AP3216C_ALSDATALOW,			/* ALS 数据寄存器低字节首地址 */
		.info_mask_separate = BIT(IIO_CHAN_INFO_RAW) |		/* 🔑 生成独立属性 raw 接口 */
			BIT(IIO_CHAN_INFO_SCALE),						/* 🔑 生成独立属性 scale 接口 */
		.scan_index = AP3216C_ALS,				/* 扫描索引 */
		.scan_type = {							/* 缓冲数据存储格式 */
			.sign = 'u',						/* 无符号数 */
			.realbits = 16,						/* 真实数据占 16 位 */
			.storagebits = 16,					/* 内存存储占 16 位 */
			.endianness = IIO_LE,				/* 小端序 */
		},
	},

	/* 2. 距离/接近 (PS) 通道 */
	{
		.type = IIO_PROXIMITY,					/* 通道类型：接近度 */
		.address = AP3216C_PSDATALOW,			/* PS 数据寄存器低字节首地址 */
		.info_mask_separate = BIT(IIO_CHAN_INFO_RAW),		/* 仅生成 raw 接口（不设比例系数） */
		.scan_index = AP3216C_PS,				/* 扫描索引 */
		.scan_type = {
			.sign = 'u',
			.realbits = 10,						/* 距离传感器为 10 位有效数据 */
			.storagebits = 16,					/* 存储扩展至 16 位 */
			.endianness = IIO_LE,
		},
	},

	/* 3. 红外光 (IR) 通道 */
	{
		.type = IIO_INTENSITY,					/* 通道类型：光强 */
		.modified = 1,							/* 启用修饰符 */
		.channel2 = IIO_MOD_LIGHT_IR,			/* 修饰符类型：红外光 */
		.address = AP3216C_IRDATALOW,			/* IR 数据寄存器低字节首地址 */
		.info_mask_separate = BIT(IIO_CHAN_INFO_RAW),		/* 仅生成 raw 接口 */
		.scan_index = AP3216C_IR,				/* 扫描索引 */
		.scan_type = {
			.sign = 'u',
			.realbits = 10,						/* 10 位有效数据 */
			.storagebits = 16,					/* 存储 16 位 */
			.endianness = IIO_LE,
		},
	},
};

/*
 * 扫描掩码，规定哪些通道在缓存使能时可以被采集
 */
static const unsigned long ap3216c_scan_masks[] = {
	BIT(AP3216C_ALS)
	| BIT(AP3216C_PS)
	| BIT(AP3216C_IR),
	0,
};

/*
 * @description	: 读取 ap3216c 指定寄存器值
 */
static unsigned char ap3216c_read_reg(struct ap3216c_dev *dev, u8 reg)
{
	u8 ret;
	unsigned int data;

	ret = regmap_read(dev->regmap, reg, &data);
	return (u8)data;
}

/*
 * @description	: 向 ap3216c 指定寄存器写入值
 */
static void ap3216c_write_reg(struct ap3216c_dev *dev, u8 reg, u8 data)
{
	regmap_write(dev->regmap, reg, data);
}

/*
 * @description		: 初始化 AP3216C 内部寄存器
 */
static int ap3216c_reginit(struct ap3216c_dev *dev)
{
	ap3216c_write_reg(dev, AP3216C_SYSTEMCONG, 0x04);		/* 硬件系统复位指令 */
	mdelay(50);												/* 延迟等待复位完成 */
	ap3216c_write_reg(dev, AP3216C_SYSTEMCONG, 0X03);		/* 开启 ALS + PS + IR */
	ap3216c_write_reg(dev, AP3216C_ALSCONFIG, 0X00);		/* ALS 转换触发设置，默认量程 0～20661 lux */
	ap3216c_write_reg(dev, AP3216C_PSLEDCONFIG, 0X13);		/* PS 红外驱动脉冲设置为 1 脉冲，100% 电流 */

	return 0;
}

/*
  * @description  	: 读取 ALS 与 IR 传感器的原始物理数据
  * @param - dev	: ap3216c 设备结构体
  * @param - reg  	: 通道寄存器基地址
  * @param - chann2 : 光敏修饰子类型 (IIO_MOD_LIGHT_BOTH 或 IIO_MOD_LIGHT_IR)
  * @param - val  	: 返回的原始数据整型值
  */
static int ap3216c_read_alsir_data(struct ap3216c_dev *dev, int reg,
				   int chann2, int *val)
{
	int ret = 0;
	unsigned char data[2];

	switch (chann2) {
	case IIO_MOD_LIGHT_BOTH:	/* 读取 ALS 数据（16 位全长） */
		ret = regmap_bulk_read(dev->regmap, reg, data, 2);
		*val = ((int)data[1] << 8) | data[0];   
		break;
	case IIO_MOD_LIGHT_IR:		/* 读取 IR 数据（低 2 位在 data[0] 的 bit[1:0]，高 8 位在 data[1]） */
		ret = regmap_bulk_read(dev->regmap, reg, data, 2);
		*val = ((int)data[1] << 2) | (data[0] & 0X03); 
		break;
	default:
		ret = -EINVAL;
		break;
	}

	if (ret) {
		return -EINVAL;
	}
		
	return IIO_VAL_INT;
}

/*
  * @description  	: 设置 ALS 环境光的量程因子
  */
static int ap3216c_write_als_scale(struct ap3216c_dev *dev, int chann2, int val)
{
	int ret = 0, i;	
	u8 d;

	switch (chann2) {
	case IIO_MOD_LIGHT_BOTH:	/* 匹配量程，写入寄存器 */
		for (i = 0; i < ARRAY_SIZE(als_scale_ap3216c); ++i) {
			if (als_scale_ap3216c[i] == val) {
				d = (i << 4);
				ret = regmap_write(dev->regmap, AP3216C_ALSCONFIG, d);
			}
		}
		break;
	default:
		ret = -EINVAL;
		break;
	}
		
	return ret;
}

/*
  * @description     	: 🔑 读函数，当读取 sysfs 属性文件时，内核回调此函数
  * @param - indio_dev	: 指向当前 IIO 设备实例的指针
  * @param - chan   	: 当前操作的通道规格说明
  * @param - val   		: 返回的值（整数部分）
  * @param - val2   	: 返回的值（小数部分，通常用于非整数返回）
  * @param - mask   	: 对应所读属性类型的掩码（RAW/SCALE）
  * @return				: 返回值类型标识，如 IIO_VAL_INT
  */
static int ap3216c_read_raw(struct iio_dev *indio_dev,
			   struct iio_chan_spec const *chan,
			   int *val, int *val2, long mask)
{
	int ret = 0;
	unsigned char data[2];
	unsigned char regdata = 0;
	struct ap3216c_dev *dev = iio_priv(indio_dev);

	switch (mask) {
	case IIO_CHAN_INFO_RAW:		/* 读取通道原始值 */
		mutex_lock(&dev->lock);
		switch (chan->type) {
		case IIO_INTENSITY:		/* 光强通道（ALS 或 IR） */
			ret = ap3216c_read_alsir_data(dev, chan->address, chan->channel2, val);
			break;
		case IIO_PROXIMITY:		/* 接近通道（PS 距离传感器，10位） */
			ret = regmap_bulk_read(dev->regmap, chan->address, data, 2);
			*val = ((int)(data[1] & 0X3F) << 4) | (data[0] & 0X0F);  
			ret = IIO_VAL_INT;
			break;
		default:
			ret = -EINVAL;
			break;
		}
		mutex_unlock(&dev->lock);
		return ret;
		
	case IIO_CHAN_INFO_SCALE:	/* 读取量程缩放比例 */
		switch (chan->type) {
		case IIO_INTENSITY:		/* 对 ALS 环境光通道读取当前量程配置并计算比例系数 */
			mutex_lock(&dev->lock);
			regdata = (ap3216c_read_reg(dev, AP3216C_ALSCONFIG) & 0X30) >> 4;
			*val  = 0;
			/* 返回扩大 1000000 倍的小数值，实际值 = 0 + als_scale_ap3216c / 1000000 */
			*val2 = als_scale_ap3216c[regdata];
			mutex_unlock(&dev->lock);
			return IIO_VAL_INT_PLUS_MICRO;	
		default:
			return -EINVAL;
		}
		return ret;
		
	default:
		return -EINVAL;
	}
	return ret;
}

/*
  * @description     	: 🔑 写函数，当向 sysfs 属性写值时被触发（如设置量程）
  * @param - indio_dev	: iio_dev 指针
  * @param - chan   	: 通道规格
  * @param - val   		: 写入的整数部分
  * @param - val2   	: 写入的小数部分（扩展倍数格式）
  * @param - mask   	: 属性类型掩码
  * @return				: 0 成功；其他负值 失败
  */
static int ap3216c_write_raw(struct iio_dev *indio_dev,
			    struct iio_chan_spec const *chan,
			    int val, int val2, long mask)
{
	int ret = 0;
	struct ap3216c_dev *dev = iio_priv(indio_dev);

	switch (mask) {
	case IIO_CHAN_INFO_SCALE:	/* 设置 ALS 环境光通道的量程因子 */
		switch (chan->type) {
		case IIO_INTENSITY:
			mutex_lock(&dev->lock);
			ret = ap3216c_write_als_scale(dev, chan->channel2, val2);
			mutex_unlock(&dev->lock);
			break;
		default:
			ret = -EINVAL;
			break;
		}
		break;
	
	default:
		ret = -EINVAL;
		break;
	}

	return ret;
}

/*
  * @description     	: 🔑 获取写数据小数格式，决定应用层写入的浮点数对应到内核放大的倍数
  * @return				: IIO_VAL_INT_PLUS_MICRO 表示量程参数为微倍（放大百万倍）
  */
static int ap3216c_write_raw_get_fmt(struct iio_dev *indio_dev,
				 struct iio_chan_spec const *chan, long mask)
{
	switch (mask) {
	case IIO_CHAN_INFO_SCALE:
		switch (chan->type) {
		case IIO_INTENSITY:
			return IIO_VAL_INT_PLUS_MICRO;
		default:				
			return IIO_VAL_INT_PLUS_MICRO;
		}
	default:
		return IIO_VAL_INT_PLUS_MICRO;
	}

	return -EINVAL;
}

/*
 * IIO 框架设备操作函数集 (iio_info)
 */
static const struct iio_info ap3216c_info = {
	.read_raw		= ap3216c_read_raw,
	.write_raw		= ap3216c_write_raw,
	.write_raw_get_fmt = &ap3216c_write_raw_get_fmt,
};

/*
 * @description     : i2c驱动的probe函数，当驱动与设备匹配以后此函数就会执行
 * @param - client  : I2C设备指针
 * @param - id      : 传统I2C ID匹配参数
 * @return          : 0 成功；其他负值 失败
 */
static int ap3216c_probe(struct i2c_client *client, const struct i2c_device_id *id)
{
	int ret;
	struct ap3216c_dev *dev;
	struct iio_dev *indio_dev;

	/*  🔑 步骤 1：申请 IIO 设备对象空间，顺便为自定义的 ap3216c_dev 结构体分配空间。
	 *     indio_dev 为 IIO 子系统管理设备对象，dev 为附加的私有自定义数据结构。
	 */
	indio_dev = devm_iio_device_alloc(&client->dev, sizeof(*dev));
	if (!indio_dev)
		return -ENOMEM;

	/* 🔑 步骤 2：通过 iio_priv 获取分配得到的自定义私有对象首地址 */
	dev = iio_priv(indio_dev); 
	dev->client = client;
	
	/* 将 iio_dev 实例作为 I2C 客户端的驱动私有数据保存起来 */
	i2c_set_clientdata(client, indio_dev);
		
	/* 初始化 regmap 配置 */
	dev->regmap_config.reg_bits = 8;		
	dev->regmap_config.val_bits = 8;		

	/* 初始化 I2C 总线接口上的 regmap，屏蔽底层协议栈的复杂数据包填充 */
	dev->regmap = regmap_init_i2c(client, &dev->regmap_config);
	if (IS_ERR(dev->regmap)) {
		ret = PTR_ERR(dev->regmap);
		goto err_regmap_init;
	}	

	mutex_init(&dev->lock);	

	/* 🔑 步骤 3：填充 IIO 核心属性 */
	indio_dev->dev.parent = &client->dev;			/* 指定父设备对象 */
	indio_dev->info = &ap3216c_info;				/* 绑定操作回调结构体 */
	indio_dev->name = AP3216C_NAME;					/* 设备名称 */
	indio_dev->modes = INDIO_DIRECT_MODE;			/* 直接读取 sysfs 文件模式 */
	indio_dev->channels = ap3216c_channels;			/* 绑定通道映射表 */
	indio_dev->num_channels = ARRAY_SIZE(ap3216c_channels); /* 通道数量 */
	indio_dev->available_scan_masks = ap3216c_scan_masks;   /* 可用的扫描通道掩码 */

	/* 🔑 步骤 4：向内核注册 IIO 设备 */
	ret = iio_device_register(indio_dev);
	if (ret < 0) {
		dev_err(&client->dev, "iio_device_register failed\n");
		goto err_iio_register;
	}

	/* 初始化 AP3216C 寄存器状态 */
	ap3216c_reginit(dev); 
	return 0;

err_iio_register:
err_regmap_init:
	/* 注销未成功注册的 IIO 设备 */
	iio_device_unregister(indio_dev);
	return ret;
}

/*
 * @description     : i2c 驱动移除注销函数
 */
static int ap3216c_remove(struct i2c_client *client)
{
	/* 从 I2C 客户端获取对应的 IIO 设备对象 */
	struct iio_dev *indio_dev = i2c_get_clientdata(client);
	struct ap3216c_dev *dev;
	
	dev = iio_priv(indio_dev);

	/* 1、销毁并释放 regmap */
	regmap_exit(dev->regmap);
	
	/* 2、注销 IIO 设备 */
	iio_device_unregister(indio_dev);
	return 0;
}

/* 传统匹配方式ID列表 */
static const struct i2c_device_id ap3216c_id[] = {
	{"alientek,ap3216c", 0},  
	{}
};

/* 设备树匹配列表 */
static const struct of_device_id ap3216c_of_match[] = {
	{ .compatible = "alientek,ap3216c" },
	{ /* Sentinel */ }
};

/* I2C 驱动结构体 */	
static struct i2c_driver ap3216c_driver = {
	.probe = ap3216c_probe,
	.remove = ap3216c_remove,
	.driver = {
			.owner = THIS_MODULE,
		   	.name = "ap3216c",
		   	.of_match_table = ap3216c_of_match, 
		   },
	.id_table = ap3216c_id,
};
		   
/*
 * @description	: 驱动入口函数
 */
static int __init ap3216c_init(void)
{
	int ret = 0;
	ret = i2c_add_driver(&ap3216c_driver);
	return ret;
}

/*
 * @description	: 驱动出口函数
 */
static void __exit ap3216c_exit(void)
{
	i2c_del_driver(&ap3216c_driver);
}

module_init(ap3216c_init);
module_exit(ap3216c_exit);
MODULE_LICENSE("GPL");
MODULE_AUTHOR("ALIENTEK");
MODULE_INFO(intree, "Y");
