/*
 * ============================================================================
 * 【27_iio/spi/icm20608.c —— Linux IIO 子系统驱动实验（SPI 接口直接模式）】
 * ============================================================================
 *
 * 一、IIO 框架在多轴传感器中的高级配置
 * ──────────────────────────────────────
 *   相比于简单的光强传感器（单通道），像 ICM20608 这种六轴传感器（三轴加速度计 + 三轴陀螺仪 + 温度传感器）
 *   具有更多的测量通道。IIO 框架提供了更加灵活的通道属性控制：
 *   
 *   1) 🔑 共享属性类型 (info_mask_shared_by_type)
 *      - 当某个属性在某一类型的通道之间是完全共用的时，应该使用该属性。
 *      - 例如本实验中：三轴加速度计（X、Y、Z）的量程比例系数 (Scale) 是共享的；
 *        三轴陀螺仪的量程比例系数也是共享的。
 *        只要在一处设置了 `in_accel_scale`，X/Y/Z 三个通道的 scale 因子都会同步发生改变。
 *
 *   2) 🔑 独立属性类型 (info_mask_separate)
 *      - 每个通道特有、互不干扰的属性。
 *      - 例如本实验中：每个轴的原始数值 (`in_accel_x_raw`、`in_accel_y_raw`)
 *        和各轴特有的校准偏差值 (`in_accel_x_calibbias` 自校准偏置属性) 是独立配置的。
 *
 * 二、多字节大端转换 (Big Endian Handling)
 * ──────────────────────────────────────
 *   ICM20608 内部寄存器是大端字节序 (Big Endian，即高字节在低地址，低字节在高地址)。
 *   但我们常用的 ARM 或 x86 处理器是小端字节序 (Little Endian)。
 *   所以在读取/写入数据时：
 *   - 读取时：调用 `regmap_bulk_read` 读得 2 字节后，必须使用 `be16_to_cpup` 进行大端转CPU字节序的处理。
 *   - 写入时：必须使用 `cpu_to_be16` 先将主机的整数转换为大端格式，然后再通过 `regmap_bulk_write` 发送给芯片。
 *
 * 三、直接模式下的自校准偏置配置 (CALIBBIAS)
 * ──────────────────────────────────────
 *   通过在通道规格定义中加入 `BIT(IIO_CHAN_INFO_CALIBBIAS)`，IIO 会在 sysfs 下自动暴露出校准偏置文件。
 *   用户可以通过往这些文件写值来直接微调芯片内部的偏置补偿寄存器，从而消除温漂或贴片组装带来的零位偏差。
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
#include <linux/regmap.h>
#include <linux/iio/iio.h>			/* 🔑 IIO 核心头文件 */
#include <linux/iio/sysfs.h>
#include <linux/iio/buffer.h>
#include <linux/iio/trigger.h>
#include <linux/iio/triggered_buffer.h>
#include <linux/iio/trigger_consumer.h>
#include <linux/unaligned/be_byteshift.h>

#define ICM20608_NAME	"icm20608"
#define ICM20608_TEMP_OFFSET	     0				/* 温度传感器零点偏差 */
#define ICM20608_TEMP_SCALE		     326800000		/* 温度灵敏度系数 (扩大了10^9倍纳单位，即326.8) */

/* 🔑 快速生成三轴传感器通道描述符的宏定义
 *   _type：通道类型（如 IIO_ACCEL 或 IIO_ANGL_VEL）
 *   _channel2：轴修饰符（如 IIO_MOD_X/Y/Z）
 *   _index：对应的扫描索引值
 */
#define ICM20608_CHAN(_type, _channel2, _index)                    \
	{                                                             \
		.type = _type,                                        \
		.modified = 1,                                        \
		.channel2 = _channel2,                                \
		.info_mask_shared_by_type = BIT(IIO_CHAN_INFO_SCALE), \
		.info_mask_separate = BIT(IIO_CHAN_INFO_RAW) |	      \
				      BIT(IIO_CHAN_INFO_CALIBBIAS),   \
		.scan_index = _index,                                 \
		.scan_type = {                                        \
				.sign = 's',                          \
				.realbits = 16,                       \
				.storagebits = 16,                    \
				.shift = 0,                           \
				.endianness = IIO_BE,                 \
			     },                                       \
	}

/* 
 * ICM20608 扫描元素通道映射索引
 */
enum inv_icm20608_scan {
	INV_ICM20608_SCAN_ACCL_X,
	INV_ICM20608_SCAN_ACCL_Y,
	INV_ICM20608_SCAN_ACCL_Z,
	INV_ICM20608_SCAN_TEMP,
	INV_ICM20608_SCAN_GYRO_X,
	INV_ICM20608_SCAN_GYRO_Y,
	INV_ICM20608_SCAN_GYRO_Z,
	INV_ICM20608_SCAN_TIMESTAMP,
};

struct icm20608_dev {
	struct spi_device *spi;		/* SPI 设备 */
	struct regmap *regmap;				/* regmap */
	struct regmap_config regmap_config;	
	struct mutex lock;
};

/*
 * icm20608 陀螺仪量程比例因子，对应满量程 250、500、1000、2000dps
 * 计算方法：满量程 250dps 对应双极性 500 / 2^16 = 0.007629 °/s/LSB。
 * 扩大 1000000 倍（微倍精度）保存为整型：7629, 15258, 30517, 61035
 */
static const int gyro_scale_icm20608[] = {7629, 15258, 30517, 61035};

/* 
 * icm20608 加速度计量程比例因子，对应满量程 2G、4G、8G、16G
 * 计算方法：量程 2G 对应双极性 4G / 2^16 = 0.000061035 G/LSB。
 * 扩大 1000000000 倍（纳倍精度）保存：61035, 122070, 244140, 488281
 */
static const int accel_scale_icm20608[] = {61035, 122070, 244140, 488281};

/*
 * 🔑 ICM20608 的通道规格映射表：包含 1 路温度通道、3 路陀螺仪通道、3 路加速度计通道
 */
static const struct iio_chan_spec icm20608_channels[] = {
	/* 1. 温度通道 */
	{
		.type = IIO_TEMP,									/* 温度通道 */
		.info_mask_separate = BIT(IIO_CHAN_INFO_RAW)		/* 提供原始数值 */
				| BIT(IIO_CHAN_INFO_OFFSET)					/* 提供零位偏差 */
				| BIT(IIO_CHAN_INFO_SCALE),					/* 提供比例因子 */
		.scan_index = INV_ICM20608_SCAN_TEMP,
		.scan_type = {
				.sign = 's',								/* 有符号数 */
				.realbits = 16,
				.storagebits = 16,
				.shift = 0,
				.endianness = IIO_BE,						/* 大端序保存 */
			     },
	},

	/* 2. 陀螺仪与加速度计通道 (共 6 个通道，使用宏快速展开配置) */
	ICM20608_CHAN(IIO_ANGL_VEL, IIO_MOD_X, INV_ICM20608_SCAN_GYRO_X),	/* 陀螺仪X轴 */
	ICM20608_CHAN(IIO_ANGL_VEL, IIO_MOD_Y, INV_ICM20608_SCAN_GYRO_Y),	/* 陀螺仪Y轴 */
	ICM20608_CHAN(IIO_ANGL_VEL, IIO_MOD_Z, INV_ICM20608_SCAN_GYRO_Z),	/* 陀螺仪Z轴 */

	ICM20608_CHAN(IIO_ACCEL, IIO_MOD_X, INV_ICM20608_SCAN_ACCL_X),		/* 加速度计X轴 */
	ICM20608_CHAN(IIO_ACCEL, IIO_MOD_Y, INV_ICM20608_SCAN_ACCL_Y),		/* 加速度计Y轴 */
	ICM20608_CHAN(IIO_ACCEL, IIO_MOD_Z, INV_ICM20608_SCAN_ACCL_Z),		/* 加速度计Z轴 */
};

/*
 * @description	: 读取指定物理寄存器（单字节）
 */
static unsigned char icm20608_read_onereg(struct icm20608_dev *dev, u8 reg)
{
	u8 ret;
	unsigned int data;

	ret = regmap_read(dev->regmap, reg, &data);
	return (u8)data;
}

/*
 * @description	: 写入指定物理寄存器（单字节）
 */
static void icm20608_write_onereg(struct icm20608_dev *dev, u8 reg, u8 value)
{
	regmap_write(dev->regmap,  reg, value);
}

/*
 * @description  	: 初始化 ICM20608 传感器寄存器状态
 */
void icm20608_reginit(struct icm20608_dev *dev)
{
	u8 value = 0;
	
	icm20608_write_onereg(dev, ICM20_PWR_MGMT_1, 0x80);		/* 复位 */
	mdelay(50);
	icm20608_write_onereg(dev, ICM20_PWR_MGMT_1, 0x01);		/* 选最佳时钟源 */
	mdelay(50);

	value = icm20608_read_onereg(dev, ICM20_WHO_AM_I);
	printk("ICM20608 ID = %#X\r\n", value);	

	icm20608_write_onereg(dev, ICM20_SMPLRT_DIV, 0x00); 	/* 输出速率等于内部采样率 */
	icm20608_write_onereg(dev, ICM20_GYRO_CONFIG, 0x18); 	/* 陀螺仪±2000dps量程 */
	icm20608_write_onereg(dev, ICM20_ACCEL_CONFIG, 0x18); 	/* 加速度计±16G量程 */
	icm20608_write_onereg(dev, ICM20_CONFIG, 0x04); 		/* 陀螺仪低通滤波带宽=20Hz */
	icm20608_write_onereg(dev, ICM20_ACCEL_CONFIG2, 0x04); /* 加速度计低通滤波带宽=21.2Hz */
	icm20608_write_onereg(dev, ICM20_PWR_MGMT_2, 0x00); 	/* 启动全部陀螺仪和加速度计通道 */
	icm20608_write_onereg(dev, ICM20_LP_MODE_CFG, 0x00); 	/* 关闭低功耗 */
	icm20608_write_onereg(dev, ICM20_INT_ENABLE, 0x01);		/* 允许数据就绪中断 */
}

/*
  * @description  	: 🔑 写入用户校准偏差值到芯片的偏移寄存器中
  * @param - dev	: 设备对象
  * @param - reg  	: 偏移量寄存器首地址
  * @param - axis  	: 目标轴（X、Y、Z 轴）
  * @param - val  	: 写入主机的校准补偿整数值
  */
static int icm20608_sensor_set(struct icm20608_dev *dev, int reg,
				int axis, int val)
{
	int ind, result;
	/* 🔑 主机整型转换成大端 16 位格式（be16）再传输给传感器 */
	__be16 d = cpu_to_be16(val);

	/* 根据对应的轴修饰符确定寄存器偏移。X轴偏移0字节，Y轴偏移2字节，Z轴偏移4字节 */
	ind = (axis - IIO_MOD_X) * 2;
	result = regmap_bulk_write(dev->regmap, reg + ind, (u8 *)&d, 2);
	if (result)
		return -EINVAL;

	return 0;
}

/*
  * @description  	: 🔑 从连续寄存器中读取物理数据并处理大端转换
  * @param - dev	: 设备对象
  * @param - reg  	: 通道数据寄存器基地址
  * @param - axis  	: 目标轴 (X, Y, Z)
  * @param - val  	: 存入转换后主机字节序数据指针
  */
static int icm20608_sensor_show(struct icm20608_dev *dev, int reg,
				   int axis, int *val)
{
	int ind, result;
	__be16 d;

	ind = (axis - IIO_MOD_X) * 2;
	/* 连续读取两个字节的数据 */
	result = regmap_bulk_read(dev->regmap, reg + ind, (u8 *)&d, 2);
	if (result)
		return -EINVAL;
	
	/* 🔑 将大端格式的大端字节数据转回主机 CPU 字节序，并做 short 有符号类型强转 */
	*val = (short)be16_to_cpup(&d);

	return IIO_VAL_INT;
}

/*
  * @description  		: 针对三种物理通道类型选择对应的寄存器读取数据
  */
static int icm20608_read_channel_data(struct iio_dev *indio_dev,
					 struct iio_chan_spec const *chan,
					 int *val)
{
	struct icm20608_dev *dev = iio_priv(indio_dev);
	int ret = 0;

	switch (chan->type) {
	case IIO_ANGL_VEL:	/* 读取陀螺仪通道值 */
		ret = icm20608_sensor_show(dev, ICM20_GYRO_XOUT_H, chan->channel2, val);  
		break;
	case IIO_ACCEL:		/* 读取加速度计通道值 */
		ret = icm20608_sensor_show(dev, ICM20_ACCEL_XOUT_H, chan->channel2, val); 
		break;
	case IIO_TEMP:		/* 读取温度值 */
		ret = icm20608_sensor_show(dev, ICM20_TEMP_OUT_H, IIO_MOD_X, val);  
		break;
	default:
		ret = -EINVAL;
		break;
	}
	return ret;
}

/*
  * @description  	: 设置陀螺仪量程寄存器
  */
static int icm20608_write_gyro_scale(struct icm20608_dev *dev, int val)
{
	int result, i;
	u8 d;

	for (i = 0; i < ARRAY_SIZE(gyro_scale_icm20608); ++i) {
		if (gyro_scale_icm20608[i] == val) {
			d = (i << 3);
			result = regmap_write(dev->regmap, ICM20_GYRO_CONFIG, d);
			if (result)
				return result;
			return 0;
		}
	}
	return -EINVAL;
}

/*
  * @description  	: 设置加速度计量程寄存器
  */
static int icm20608_write_accel_scale(struct icm20608_dev *dev, int val)
{
	int result, i;
	u8 d;

	for (i = 0; i < ARRAY_SIZE(accel_scale_icm20608); ++i) {
		if (accel_scale_icm20608[i] == val) {
			d = (i << 3);
			result = regmap_write(dev->regmap, ICM20_ACCEL_CONFIG, d);
			if (result)
				return result;
			return 0;
		}
	}
	return -EINVAL;
}

/*
  * @description     	: 🔑 读函数，当读取 sysfs 中的文件属性时最终会回调此函数
  * @param - indio_dev	: IIO 设备对象
  * @param - chan   	: 读取的通道实例
  * @param - val   		: 整数部分返回值
  * @param - val2   	: 小数部分返回值
  * @param - mask   	: 对应所读属性类型的掩码（RAW/SCALE/OFFSET/CALIBBIAS）
  */
static int icm20608_read_raw(struct iio_dev *indio_dev,
			   struct iio_chan_spec const *chan,
			   int *val, int *val2, long mask)
{
	struct icm20608_dev *dev = iio_priv(indio_dev);
	int ret = 0;
	unsigned char regdata = 0;

	switch (mask) {
	case IIO_CHAN_INFO_RAW:								/* 1. 读取通道原始值 */
		mutex_lock(&dev->lock);
		ret = icm20608_read_channel_data(indio_dev, chan, val); 	
		mutex_unlock(&dev->lock);
		return ret;
		
	case IIO_CHAN_INFO_SCALE:							/* 2. 读取量程缩放比 */
		switch (chan->type) {
		case IIO_ANGL_VEL:								/* 陀螺仪的比例因子，单位：微量 */
			mutex_lock(&dev->lock);
			regdata = (icm20608_read_onereg(dev, ICM20_GYRO_CONFIG) & 0X18) >> 3;
			*val  = 0;
			*val2 = gyro_scale_icm20608[regdata];
			mutex_unlock(&dev->lock);
			return IIO_VAL_INT_PLUS_MICRO;	
			
		case IIO_ACCEL:									/* 加速度计的比例因子，单位：纳量 */
			mutex_lock(&dev->lock);
			regdata = (icm20608_read_onereg(dev, ICM20_ACCEL_CONFIG) & 0X18) >> 3;
			*val = 0;
			*val2 = accel_scale_icm20608[regdata];
			mutex_unlock(&dev->lock);
			return IIO_VAL_INT_PLUS_NANO;
			
		case IIO_TEMP:									/* 温度灵敏度系数 */
			*val = ICM20608_TEMP_SCALE / 1000000;
			*val2 = ICM20608_TEMP_SCALE % 1000000;
			return IIO_VAL_INT_PLUS_MICRO;	
		default:
			return -EINVAL;
		}
		return ret;
		
	case IIO_CHAN_INFO_OFFSET:							/* 3. 温度传感偏移量 */
		switch (chan->type) {
		case IIO_TEMP:
			*val = ICM20608_TEMP_OFFSET;
			return IIO_VAL_INT;
		default:
			return -EINVAL;
		}
		return ret;
		
	case IIO_CHAN_INFO_CALIBBIAS:						/* 4. 读取偏置校准属性 */
		switch (chan->type) {
		case IIO_ANGL_VEL:		/* 读取陀螺仪偏置寄存器值 */
			mutex_lock(&dev->lock);
			ret = icm20608_sensor_show(dev, ICM20_XG_OFFS_USRH, chan->channel2, val);
			mutex_unlock(&dev->lock);
			return ret;
		case IIO_ACCEL:			/* 读取加速度偏置寄存器值 */
			mutex_lock(&dev->lock);	
			ret = icm20608_sensor_show(dev, ICM20_XA_OFFSET_H, chan->channel2, val);
			mutex_unlock(&dev->lock);
			return ret;
		default:
			return -EINVAL;
		}
		
	default:
		return -EINVAL;
	}
}	

/*
  * @description     	: 🔑 写函数，向 sysfs 中的通道属性写值时内核回调此函数
  * @param - val2   	: 写入的小数值参数（配合 get_fmt 还原计算）
  */
static int icm20608_write_raw(struct iio_dev *indio_dev,
			    struct iio_chan_spec const *chan,
			    int val, int val2, long mask)
{
	struct icm20608_dev *dev = iio_priv(indio_dev);
	int ret = 0;

	switch (mask) {
	case IIO_CHAN_INFO_SCALE:	/* 1. 修改设备量程因子 */
		switch (chan->type) {
		case IIO_ANGL_VEL:		/* 设定陀螺仪满量程 */
			mutex_lock(&dev->lock);
			ret = icm20608_write_gyro_scale(dev, val2);
			mutex_unlock(&dev->lock);
			break;
		case IIO_ACCEL:			/* 设定加速度计满量程 */
			mutex_lock(&dev->lock);
			ret = icm20608_write_accel_scale(dev, val2);
			mutex_unlock(&dev->lock);
			break;
		default:
			ret = -EINVAL;
			break;
		}
		break;
		
	case IIO_CHAN_INFO_CALIBBIAS:	/* 2. 修改设备自校准偏置寄存器 */
		switch (chan->type) {
		case IIO_ANGL_VEL:		/* 设置陀螺仪校准偏差值 */
			mutex_lock(&dev->lock);
			ret = icm20608_sensor_set(dev, ICM20_XG_OFFS_USRH,
									    chan->channel2, val);
			mutex_unlock(&dev->lock);
			break;
		case IIO_ACCEL:			/* 设置加速度校准偏差值 */
			mutex_lock(&dev->lock);
			ret = icm20608_sensor_set(dev, ICM20_XA_OFFSET_H,
							             chan->channel2, val);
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
  * @description     	: 配置量程参数值的小数精度格式
  * @return				: 陀螺仪返回 IIO_VAL_INT_PLUS_MICRO (百万倍)；加速度计返回 IIO_VAL_INT_PLUS_NANO (十亿倍)
  */
static int icm20608_write_raw_get_fmt(struct iio_dev *indio_dev,
				 struct iio_chan_spec const *chan, long mask)
{
	switch (mask) {
	case IIO_CHAN_INFO_SCALE:
		switch (chan->type) {
		case IIO_ANGL_VEL:		
			return IIO_VAL_INT_PLUS_MICRO;
		default:				
			return IIO_VAL_INT_PLUS_NANO;
		}
	default:
		return IIO_VAL_INT_PLUS_MICRO;
	}
	return -EINVAL;
}

/*
 * IIO 回调接口配置变量
 */
static const struct iio_info icm20608_info = {
	.read_raw		= icm20608_read_raw,
	.write_raw		= icm20608_write_raw,
	.write_raw_get_fmt = &icm20608_write_raw_get_fmt,
};

/*
  * @description    : spi 驱动的 probe 匹配初始化函数
  */	
static int icm20608_probe(struct spi_device *spi)
{
	int ret;
	struct icm20608_dev *dev;
	struct iio_dev *indio_dev;

	/* 🔑 1. 申请并分配 IIO 设备结构及其私有自定义结构空间 */
	indio_dev = devm_iio_device_alloc(&spi->dev, sizeof(*dev));
	if (!indio_dev)
		return -ENOMEM;

	/* 2. 提取私有自定义结构体指针并保存设备实例 */
	dev = iio_priv(indio_dev); 
	dev->spi = spi;
	/* 将 indio_dev 设置为 SPI device 驱动的私有数据 */
	spi_set_drvdata(spi, indio_dev);    		
	mutex_init(&dev->lock);

	/* 🔑 3. 填充 IIO 核心层属性 */
	indio_dev->dev.parent = &spi->dev;
	indio_dev->info = &icm20608_info;
	indio_dev->name = ICM20608_NAME;	
	indio_dev->modes = INDIO_DIRECT_MODE;	/* 采用直接读取模式，仅支持通过 sysfs 交互 */
	indio_dev->channels = icm20608_channels;
	indio_dev->num_channels = ARRAY_SIZE(icm20608_channels);

	/* 🔑 4. 注册 IIO 设备 */
	ret = iio_device_register(indio_dev);
	if (ret < 0) {
		dev_err(&spi->dev, "iio_device_register failed\n");
		goto err_iio_register;
	}

	/* 5. 设置 regmap 寄存器参数 */
	dev->regmap_config.reg_bits = 8;			
	dev->regmap_config.val_bits = 8;			
	dev->regmap_config.read_flag_mask = 0x80;  /* 设置 SPI 读掩码：读指令时寄存器最高位必须置 1 */

	/* 🔑 6. 初始化 SPI 接口的 regmap */
	dev->regmap = regmap_init_spi(spi, &dev->regmap_config);
	if (IS_ERR(dev->regmap)) {
		ret = PTR_ERR(dev->regmap);
		goto err_regmap_init;
	}

	/* 7. 初始化 spi_device 参数为 MODE 0 */
	spi->mode = SPI_MODE_0;	
	spi_setup(spi);
	
	/* 初始化配置 ICM20608 寄存器 */
	icm20608_reginit(dev);	
	return 0;

err_regmap_init:
    iio_device_unregister(indio_dev);
err_iio_register:
	return ret;
}

/*
 * @description     : spi 驱动注销
 */
static int icm20608_remove(struct spi_device *spi)
{
	/* 从 SPI device 驱动数据中获取保存的 IIO 设备对象 */
	struct iio_dev *indio_dev = spi_get_drvdata(spi);
	struct icm20608_dev *dev;
	
	dev = iio_priv(indio_dev);

	/* 1. 注销并删除 regmap */ 
	regmap_exit(dev->regmap);

	/* 2. 注销 IIO 设备 */
	iio_device_unregister(indio_dev);
	return 0;
}

/* ID 匹配表 */
static const struct spi_device_id icm20608_id[] = {
	{"alientek,icm20608", 0},
	{}
};

/* 设备树匹配表 */
static const struct of_device_id icm20608_of_match[] = {
	{ .compatible = "alientek,icm20608" },
	{ /* Sentinel */ }
};

/* SPI 驱动 */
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
 * @description	: 驱动加载入口
 */
static int __init icm20608_init(void)
{
	return spi_register_driver(&icm20608_driver);
}

/*
 * @description	: 驱动卸载出口
 */
static void __exit icm20608_exit(void)
{
	spi_unregister_driver(&icm20608_driver);
}

module_init(icm20608_init);
module_exit(icm20608_exit);
MODULE_LICENSE("GPL");
MODULE_AUTHOR("ALIENTEK");
MODULE_INFO(intree, "Y");
