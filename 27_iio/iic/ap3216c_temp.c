/*
 * ============================================================================
 * 【27_iio/iic/ap3216c_temp.c —— Linux IIO 子系统驱动（带触发缓冲区 Triggered Buffer 模式）】
 * ============================================================================
 *
 * 一、什么是 IIO 触发缓冲区 (Triggered Buffer)？
 * ──────────────────────────────────────
 *   在一些高性能传感器或高速连续数据采集的应用中，不能使用简单的 `INDIO_DIRECT_MODE` (直接 sysfs 轮询文件读取)，
 *   因为这样会导致严重的 CPU 资源浪费且采集频率不稳定。
 *   IIO 提供了强大的 **触发缓冲区** 架构：
 *   1. 触发器 (Trigger)
 *      - 控制数据何时开始传输（例如：硬件 GPIO 中断、内核定时器、软件触发事件）。
 *      - 触发器激活后，它会分发给所有注册的消费者（即本驱动的 Handler）。
 *   2. 环形缓冲区 (Ring Buffer)
 *      - 保存被触发读出的数据，数据通过内核级缓冲区与用户空间设备节点（如 `/dev/iio:device0`）相通。
 *   3. 触发处理程序 (Trigger Handler)
 *      - 当触发器事件到达时，内核调用该回调，负责读出传感器多通道数据并打包推入缓冲区。
 *
 * 二、Triggered Buffer 的核心工作流
 * ──────────────────────────────────────
 *   【硬件中断触发采集流程】：
 *   AP3216C 的 INT 引脚产生低电平中断 -> 触发 `iio_trigger_generic_data_rdy_poll` 中断处理 ->
 *   调用 `iio_trigger_poll` 激活内核触发器 -> 内核线程调用 `ap3216c_trigger_handler` ->
 *   `ap3216c_trigger_handler` 读出 6 字节传感器数据 -> 
 *   调用 `iio_push_to_buffers_with_timestamp` 将数据连同时间戳推送到 IIO 缓存区 ->
 *   用户应用阻塞读取 `/dev/iio:device0` 读取该采集批次的数据包。
 *
 * 三、本程序中用到的 IIO Trigger APIs
 * ──────────────────────────────────────
 *   1) 🔑 devm_iio_triggered_buffer_setup()
 *      - 设置当前 IIO 设备的触发缓冲。
 *      - 参数 1：父设备对象指针。
 *      - 参数 2：iio_dev 实例。
 *      - 参数 3：`iio_pollfunc_store_time` 采集当前时间戳的通用 pollfunc 预设。
 *      - 参数 4：自定义触发器下半部 Handler (`ap3216c_trigger_handler`)。
 *
 *   2) 🔑 devm_iio_trigger_alloc()
 *      - 分配一个触发器对象 `struct iio_trigger`。它会在 sysfs 中作为一个独立的触发源设备公开。
 *
 *   3) 🔑 devm_iio_trigger_register()
 *      - 向 IIO 子系统注册分配好的触发器。
 *
 *   4) 🔑 devm_request_irq()
 *      - 向内核申请 GPIO 中断。此中断由 AP3216C 的 INT 引脚低电平触发。
 *      - 绑定的中断服务例程为 `iio_trigger_generic_data_rdy_poll`，其功能就是通知触发器开始广播。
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
#include <linux/iio/iio.h>
#include <linux/iio/sysfs.h>
#include <linux/iio/trigger_consumer.h>
#include <linux/iio/buffer.h>
#include <linux/iio/triggered_buffer.h>
#include <linux/unaligned/be_byteshift.h>
#include <linux/iio/trigger.h>
#include "ap3216creg.h"

#define AP3216C_NAME			"ap3216c"
#define AP3216C_PSINT_STATE		0x02		/* PS 接近中断状态位 */
#define AP3216C_ALSINT_STATE	0x01		/* ALS 环境光中断状态位 */

/* 
 * AP3216C 扫描元素索引枚举
 */
enum inv_icm20608_scan {
	AP3216C_ALS,
	AP3216C_PS,
	AP3216C_IR,
};

/* 
 * 环境光传感器分辨率放大倍率数组
 */
static const int als_scale_ap3216c[] = {315000, 78800, 19700, 4900};

struct ap3216c_dev {
	struct i2c_client *client;	/* i2c 设备 */
	struct regmap *regmap;				/* regmap */
	struct regmap_config regmap_config;	
	struct mutex lock;
	struct iio_trigger  *trig;	/* 🔑 触发器实例指针 */
};

/*
 * ap3216c 通道，1路ALS，1路PS，1路IR
 */
static const struct iio_chan_spec ap3216c_channels[] = {
	/* ALS通道 */
	{
		.type = IIO_INTENSITY,
		.modified = 1,
		.channel2 = IIO_MOD_LIGHT_BOTH,
		.address = AP3216C_ALSDATALOW,
		.info_mask_separate = BIT(IIO_CHAN_INFO_RAW) |
			BIT(IIO_CHAN_INFO_SCALE),
		.scan_index = AP3216C_ALS,
		.scan_type = {
			.sign = 'u',
			.realbits = 16,
			.storagebits = 16,
			.endianness = IIO_LE,
		},
	},

	/* PS通道 */
	{
		.type = IIO_PROXIMITY,
		.address = AP3216C_PSDATALOW,
		.info_mask_separate = BIT(IIO_CHAN_INFO_RAW),
		.scan_index = AP3216C_PS,
		.scan_type = {
			.sign = 'u',
			.realbits = 10,
			.storagebits = 16,
			.endianness = IIO_LE,
		},
	},

	/* IR通道 */
	{
		.type = IIO_INTENSITY,
		.modified = 1,
		.channel2 = IIO_MOD_LIGHT_IR,
		.address = AP3216C_IRDATALOW,
		.info_mask_separate = BIT(IIO_CHAN_INFO_RAW),
		.scan_index = AP3216C_IR,
		.scan_type = {
			.sign = 'u',
			.realbits = 10,
			.storagebits = 16,
			.endianness = IIO_LE,
		},
	},
};

/*
 * 扫描掩码：启动所有三路通道
 */
static const unsigned long ap3216c_scan_masks[] = {
	BIT(AP3216C_ALS)
	| BIT(AP3216C_PS)
	| BIT(AP3216C_IR),
	0,
};

/*
 * @description	: 读取指定寄存器值
 */
static unsigned char ap3216c_read_reg(struct ap3216c_dev *dev, u8 reg)
{
	u8 ret;
	unsigned int data;

	ret = regmap_read(dev->regmap, reg, &data);
	return (u8)data;
}

/*
 * @description	: 向指定寄存器写入值
 */
static void ap3216c_write_reg(struct ap3216c_dev *dev, u8 reg, u8 data)
{
	regmap_write(dev->regmap, reg, data);
}

/*
 * @description		: 初始化 AP3216C 并开启中断相关配置
 */
static int ap3216c_reginit(struct ap3216c_dev *dev)
{
	ap3216c_write_reg(dev, AP3216C_SYSTEMCONG, 0x04);		/* 复位设备 */
	mdelay(50);
	ap3216c_write_reg(dev, AP3216C_SYSTEMCONG, 0X03);		/* 开启 ALS + PS + IR */
	ap3216c_write_reg(dev, AP3216C_ALSCONFIG, 0X00);		/* ALS 量程为 0～20661 lux */
	ap3216c_write_reg(dev, AP3216C_PSLEDCONFIG, 0X13);		/* IR LED 1脉冲，100%电流 */
	
	/* 🔑 以下为配合中断增加的操作：
	 * 1. 设置 ALS 和 PS 中断为“读清零”（读取寄存器时清除中断标志）。
	 * 2. 连续 2 次转换在门限外则触发中断，并且设定 PS 接近传感器的增益为 2。
	 */
	ap3216c_write_reg(dev, AP3216C_INTCLEAR, 0X00);			
	ap3216c_write_reg(dev, AP3216C_PSCONFIG, 0X05);			

	/* 🔑 设置 ALS 中断上限与下限触发门限值
	 * 为了使测试中断更容易触发，设定下限为 65535 (0xFFFF)，上限为 0 (0x0000)，
	 * 这样无论光强如何，都必将处于门限区外而不断发送中断。
	 */
	ap3216c_write_reg(dev, AP3216C_ALS_LOWTHRE_L, 0Xff);
	ap3216c_write_reg(dev, AP3216C_ALS_LOWTHRE_H, 0Xff);
	ap3216c_write_reg(dev, AP3216C_ALS_HIGTHRE_L, 0X00);
	ap3216c_write_reg(dev, AP3216C_ALS_HIGTHRE_H, 0X00);			

	/* 读一次高字节数据以作为清除初始中断标志的手段 */
	ap3216c_read_reg(dev, AP3216C_ALSDATAHIGH);
	ap3216c_read_reg(dev, AP3216C_PSDATAHIGH);

	return 0;
}

/*
  * @description  	: 读取 ALS/IR 原始通道数据
  */
static int ap3216c_read_alsir_data(struct ap3216c_dev *dev, int reg,
				   int chann2, int *val)
{
	int ret = 0;
	unsigned char data[2];

	switch (chann2) {
	case IIO_MOD_LIGHT_BOTH:
		ret = regmap_bulk_read(dev->regmap, reg, data, 2);
		*val = ((int)data[1] << 8) | data[0];   
		break;
	case IIO_MOD_LIGHT_IR:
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
  * @description  	: 设置环境光 ALS 量程缩放因子
  */
static int ap3216c_write_als_scale(struct ap3216c_dev *dev, int chann2, int val)
{
	int ret = 0, i;	
	u8 d;

	switch (chann2) {
	case IIO_MOD_LIGHT_BOTH:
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
  * @description     	: sysfs 属性读取函数回调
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
	case IIO_CHAN_INFO_RAW:
		mutex_lock(&dev->lock);
		switch (chan->type) {
		case IIO_INTENSITY:
			ret = ap3216c_read_alsir_data(dev, chan->address, chan->channel2, val);
			break;
		case IIO_PROXIMITY:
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
	case IIO_CHAN_INFO_SCALE:
		switch (chan->type) {
		case IIO_INTENSITY:
			mutex_lock(&dev->lock);
			regdata = (ap3216c_read_reg(dev, AP3216C_ALSCONFIG) & 0X30) >> 4;
			*val  = 0;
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
  * @description     	: sysfs 属性写入值回调
  */
static int ap3216c_write_raw(struct iio_dev *indio_dev,
			    struct iio_chan_spec const *chan,
			    int val, int val2, long mask)
{
	int ret = 0;
	struct ap3216c_dev *dev = iio_priv(indio_dev);

	/* 🔑 在写操作前，先通过 iio_device_claim_direct_mode 独占直接模式，
	 *    防止在缓冲区运行时动态修改敏感的硬件参数（如量程倍率等）
	 */
	iio_device_claim_direct_mode(indio_dev);
	switch (mask) {
	case IIO_CHAN_INFO_SCALE:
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

	/* 🔑 释放 direct 模式 */
	iio_device_release_direct_mode(indio_dev);
	return ret;
}

/*
  * @description     	: 写入参数时的数据格式获取回调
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
 * IIO 驱动操作接口表
 */
static const struct iio_info ap3216c_info = {
	.read_raw		= ap3216c_read_raw,
	.write_raw		= ap3216c_write_raw,
	.write_raw_get_fmt = &ap3216c_write_raw_get_fmt,
};

/*
 * @description ：🔑 顶半部中断处理函数。
 *                AP3216C 的 INT 物理中断脚发生下降沿时触发此中断。
 *                它的唯一任务就是调用 iio_trigger_poll 来唤醒绑定的触发器底半部 Handler。
 */
irqreturn_t iio_trigger_generic_data_rdy_poll(int irq, void *private)
{
	iio_trigger_poll(private);
	return IRQ_HANDLED;
}

/*
  * @description     : 🔑 触发器底半部线程化处理程序 (Trigger Handler)。
  *                    由触发器广播调起，在此处获取各传感器通道物理值并存入缓冲。
  * @param - irq  	 : 中断号
  * @param - p   	 : 内含指向 iio_dev 指针的 IIO pollfunc 结构体指针
  */
irqreturn_t ap3216c_trigger_handler(int irq, void *p)
{
	int ret = 0;
	struct iio_poll_func *pf = p;
	struct iio_dev *indio_dev = pf->indio_dev;
	struct ap3216c_dev *dev = iio_priv(indio_dev);
	int regdata = 0;
	u8 data[6];
	u8 i = 0;

	printk("ap3216c_trigger_handler\r\n");

	mutex_lock(&dev->lock);

	/* 读取中断状态寄存器，校验并打印当前具体是哪个模块产生的中断 */
	regdata = ap3216c_read_reg(dev, AP3216C_INTSTATUS);
	printk("ap3216c int status = %#X\r\n", regdata);
	if(regdata & AP3216C_ALSINT_STATE) {
		printk("ap3216c als int\r\n");
	}	
	if(regdata & AP3216C_PSINT_STATE) {
		printk("ap3216c ps int\r\n");
	}	

	/* 连续读取 6 个寄存器（包含了 IR, ALS, PS 所有的光电传感值，对应三个通道） */
	for(i = 0; i < 6; i++) {
		data[i] = ap3216c_read_reg(dev, AP3216C_IRDATALOW + i);	
	}

	if (ret)
		goto end_session;

	/* 🔑 将 6 字节的数据包附加当前时间戳 pf->timestamp 一同推送入 IIO 缓冲队列中 */
	iio_push_to_buffers_with_timestamp(indio_dev, data, pf->timestamp);

end_session:
	mutex_unlock(&dev->lock);
	
	/* 🔑 通知触发器框架当前数据处理已全部完成 */
	iio_trigger_notify_done(indio_dev->trig);

	return IRQ_HANDLED;
}

/*
  * @description     : 触发器使能/关闭状态转换回调
  */
static int ap3216c_trigger_set_state(struct iio_trigger *trig,
					      bool state)
{
	int ret = 0;
	struct iio_dev *indio_dev = iio_trigger_get_drvdata(trig);
	struct ap3216c_dev *dev = iio_priv(indio_dev);

	mutex_lock(&dev->lock);
	if (state) {
		/* 可以用于在此使能芯片的硬件中断引脚输出 */
	} else {
		/* 关闭芯片的硬件中断引脚输出 */
	}
	mutex_unlock(&dev->lock);

	return ret;
}

/*
 * 触发器操作函数集表
 */
static const struct iio_trigger_ops ap3216c_trigger_ops = {
	.set_trigger_state = &ap3216c_trigger_set_state,
};

/*
 * @description     : i2c 驱动 probe 匹配函数
 */
static int ap3216c_probe(struct i2c_client *client, const struct i2c_device_id *id)
{
	int ret;
	struct ap3216c_dev *dev;
	struct iio_dev *indio_dev;

	/* 1、申请 iio_dev 内存以及附加私有数据 */
	indio_dev = devm_iio_device_alloc(&client->dev, sizeof(*dev));
	if (!indio_dev)
		return -ENOMEM;

	/* 2、获取私有结构体地址并保存 client 实例 */
	dev = iio_priv(indio_dev); 
	dev->client = client;
	
	i2c_set_clientdata(client, indio_dev);
		
	/* 初始化 regmap */
	dev->regmap_config.reg_bits = 8;		
	dev->regmap_config.val_bits = 8;		

	dev->regmap = regmap_init_i2c(client, &dev->regmap_config);
	if (IS_ERR(dev->regmap)) {
		ret = PTR_ERR(dev->regmap);
		goto err_regmap_init;
	}	

	mutex_init(&dev->lock);	

	/* 4、配置 iio_dev 基本信息 */
	indio_dev->dev.parent = &client->dev;
	indio_dev->info = &ap3216c_info;
	indio_dev->name = AP3216C_NAME;	
	indio_dev->modes = INDIO_DIRECT_MODE;	
	indio_dev->channels = ap3216c_channels;
	indio_dev->num_channels = ARRAY_SIZE(ap3216c_channels);
	indio_dev->available_scan_masks = ap3216c_scan_masks;

	/* 🔑 5、触发缓冲区初始化与设置（数据时间戳采集回调 + 触发数据处理回调） */
	ret = devm_iio_triggered_buffer_setup(&client->dev, indio_dev,
						 iio_pollfunc_store_time,
						 ap3216c_trigger_handler,
						 NULL);

	/* 🔑 6、分配一个新的 IIO 触发器对象 */
	dev->trig = devm_iio_trigger_alloc(&indio_dev->dev,
					  "%s-dev%d",
					  indio_dev->name,
					  indio_dev->id);
	if (!dev->trig){
		ret = -ENOMEM;
		goto err_iio_trriger_alloc;
	}

	dev->trig->dev.parent = regmap_get_device(dev->regmap);
	dev->trig->ops = &ap3216c_trigger_ops;
	/* 将当前 IIO 设备绑定为此触发器的私有驱动数据 */
	iio_trigger_set_drvdata(dev->trig, indio_dev);

	/* 🔑 7、向内核注册该触发器 */
	ret = devm_iio_trigger_register(&indio_dev->dev, dev->trig);
	
	/* 将当前 iio_dev 的活动触发器指向新创建的这个触发器 */
	indio_dev->trig = iio_trigger_get(dev->trig);

	/* 🔑 8、申请 GPIO 中断以作为硬件触发源。
	 *    - 中断服务函数绑定为顶半部的 iio_trigger_generic_data_rdy_poll
	 *    - 触发方式设为下降沿触发 (IRQF_TRIGGER_FALLING)
	 *    - 将创建的触发器 dev->trig 作为 private 指针传递进去
	 */
	ret = devm_request_irq(&indio_dev->dev, client->irq,
			       &iio_trigger_generic_data_rdy_poll,
			       IRQF_TRIGGER_FALLING,
			       "ap3216c",
			       dev->trig);
	if (ret) {
		goto err_irq_request;
	}

	/* 🔑 9、注册 IIO 设备 */
	ret = iio_device_register(indio_dev);
	if (ret < 0) {
		dev_err(&client->dev, "iio_device_register failed\n");
		goto err_iio_register;
	}

	/* 配置寄存器开始转换并触发中断机制 */
	ap3216c_reginit(dev); 
	return 0;

err_irq_request:
err_iio_register:
err_iio_trriger_alloc:
err_regmap_init:
	iio_device_unregister(indio_dev);
	return ret;
}

/*
 * @description     : i2c 驱动注销
 */
static int ap3216c_remove(struct i2c_client *client)
{
	struct iio_dev *indio_dev = i2c_get_clientdata(client);
	struct ap3216c_dev *dev;
	
	dev = iio_priv(indio_dev);

	/* 1、释放 regmap */
	regmap_exit(dev->regmap);
	/* 2、注销 IIO 设备 */
	iio_device_unregister(indio_dev);
	return 0;
}

/* ID 匹配表 */
static const struct i2c_device_id ap3216c_id[] = {
	{"alientek,ap3216c", 0},  
	{}
};

/* 设备树 OF 匹配表 */
static const struct of_device_id ap3216c_of_match[] = {
	{ .compatible = "alientek,ap3216c" },
	{ /* Sentinel */ }
};

/* I2C 驱动 */	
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
 * @description	: 驱动加载入口
 */
static int __init ap3216c_init(void)
{
	int ret = 0;
	ret = i2c_add_driver(&ap3216c_driver);
	return ret;
}

/*
 * @description	: 驱动卸载出口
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
