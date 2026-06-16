/*
 * ============================================================================
 * 【26_regmap/iic/ap3216c.c —— Linux Regmap API 框架（I2C总线应用）】
 * ============================================================================
 *
 * 一、什么是 Regmap？
 * ──────────────────────────────────────
 *   Regmap (Register Map) 是 Linux 内核 3.1 引入的一个通用寄存器抽象映射框架。
 *   在传统的 Linux 驱动中，若设备是 I2C 接口，开发者需要调用 `i2c_transfer` 等 I2C 子系统 API；
 *   若设备是 SPI 接口，则需要调用 `spi_write` / `spi_read` 等 SPI 子系统 API。
 *   这导致驱动的业务逻辑（操作什么寄存器）与底层通信总线高度耦合。
 *
 *   🔑 Regmap 的核心价值：
 *   - 统一接口：将所有总线的读写操作抽象为 `regmap_read`、`regmap_write`、`regmap_bulk_read` 等。
 *   - 降低耦合：驱动主体只管读写寄存器，底层的通信协议（I2C/SPI 等）交给 Regmap 框架处理。
 *   - 缓存机制 (Cache)：Regmap 提供了寄存器值缓存，避免频繁从物理总线读取只读/不变寄存器，极大提升效率。
 *   - 自动加锁：内置自旋锁/互斥锁，确保并发读写寄存器时的线程安全。
 *
 * 二、Regmap 核心配置结构体 (struct regmap_config)
 * ──────────────────────────────────────
 *   通过 `regmap_config` 定义设备的寄存器规格，常见参数有：
 *   - `reg_bits`：寄存器物理地址的位数（如 8 位、16 位等）。
 *   - `val_bits`：寄存器物理数值的位数（如 8 位、16 位等）。
 *   - `read_flag_mask`：读操作地址掩码（常见于 SPI 设备中，读指令需将寄存器最高位置 1，此时可设为 0x80）。
 *   - `write_flag_mask`：写操作地址掩码。
 *   - `max_register`：最大寄存器地址。
 *
 * 三、本例程（AP3216C I2C 版）的 Regmap 初始化流程
 * ──────────────────────────────────────
 *   1. 在 `ap3216c_probe` 中设置 `regmap_config.reg_bits = 8` 和 `val_bits = 8`。
 *   2. 调用 `regmap_init_i2c(client, &config)` 初始化并取得 `struct regmap *` 句柄。
 *   3. 读寄存器改用 `regmap_read(dev->regmap, reg, &val)`。
 *   4. 写寄存器改用 `regmap_write(dev->regmap, reg, val)`。
 *   5. 在 `remove` 阶段/出错处理阶段调用 `regmap_exit(regmap)` 销毁和释放 regmap 资源。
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
#include "ap3216creg.h"
#include <linux/regmap.h>		/* 🔑 引入 Linux Regmap 框架头文件 */

#define AP3216C_CNT	1
#define AP3216C_NAME	"ap3216c"

/* ap3216c 设备结构体 */
struct ap3216c_dev {
	struct i2c_client *client;	/* I2C 客户端 */
	dev_t devid;				/* 设备号 */
	struct cdev cdev;			/* 字符设备结构 */
	struct class *class;		/* 类 */
	struct device *device;		/* 设备 */
	struct device_node	*nd; 	/* 设备树节点 */
	unsigned short ir, als, ps;	/* 三个光传感器的原始数据（红外、环境光、接近传感器） */
	struct regmap *regmap;		/* 🔑 Regmap 结构体指针，负责统一管理寄存器读写 */
	struct regmap_config regmap_config;	/* 🔑 Regmap 配置结构体 */
};

/*
 * @description	: 🔑 通过 Regmap 读取 ap3216c 指定寄存器值（单字节读取）
 * @param - dev:  ap3216c设备
 * @param - reg:  要读取的寄存器地址
 * @return 	  :   读取到的寄存器值
 */
static unsigned char ap3216c_read_reg(struct ap3216c_dev *dev, u8 reg)
{
	u8 ret;
	unsigned int data;

	/* 🔑 调用 regmap_read 从 I2C 设备中读取寄存器值。
	 *    - 参数 1：设备所拥有的 regmap 实例指针
	 *    - 参数 2：寄存器物理地址
	 *    - 参数 3：用于接收读取到数据的无符号整型指针（Regmap 要求使用 unsigned int 接收）
	 */
	ret = regmap_read(dev->regmap, reg, &data);
	return (u8)data;
}

/*
 * @description	: 🔑 通过 Regmap 向 ap3216c 指定寄存器写入指定的值（单字节写入）
 * @param - dev:  ap3216c设备
 * @param - reg:  要写入的寄存器地址
 * @param - data: 要写入的值
 * @return   :    无
 */
static void ap3216c_write_reg(struct ap3216c_dev *dev, u8 reg, u8 data)
{
	/* 🔑 调用 regmap_write 直接向 regmap 对应的寄存器写值，隐藏了底层具体的 I2C 消息包封装细节 */
	regmap_write(dev->regmap, reg, data);
}

/*
 * @description	: 读取AP3216C的数据，读取原始数据，包括ALS,PS和IR
 * @param - dev	: ap3216c设备
 * @return 		: 无
 */
void ap3216c_readdata(struct ap3216c_dev *dev)
{
	unsigned char i = 0;
	unsigned char buf[6];
	
	/* 循环读取所有传感器数据寄存器（0x0A 到 0x0F 共 6 个寄存器） */
	for(i = 0; i < 6; i++) {
		buf[i] = ap3216c_read_reg(dev, AP3216C_IRDATALOW + i);	
	}

	if(buf[0] & 0X80) 	/* IR_OF（红外溢出）位为1,则数据无效 */
		dev->ir = 0;					
	else 				/* 组装 IR 传感器数据（10位分辨率） */
		dev->ir = ((unsigned short)buf[1] << 2) | (buf[0] & 0X03); 			
	
	/* 组装 ALS 传感器数据（16位分辨率） */
	dev->als = ((unsigned short)buf[3] << 8) | buf[2];	
	
	if(buf[4] & 0x40)	/* PS_OF（接近传感器溢出）位为1,则数据无效 */
		dev->ps = 0;    													
	else 				/* 组装 PS 传感器数据（10位分辨率） */
		dev->ps = ((unsigned short)(buf[5] & 0X3F) << 4) | (buf[4] & 0X0F); 
}

/*
 * @description		: 打开设备
 * @param - inode 	: 传递给驱动的inode
 * @param - filp 	: 设备文件
 * @return 			: 0 成功
 */
static int ap3216c_open(struct inode *inode, struct file *filp)
{
	/* 从file结构体获取cdev的指针，再根据cdev获取ap3216c_dev结构体的首地址 */
	struct cdev *cdev = filp->f_path.dentry->d_inode->i_cdev;
	struct ap3216c_dev *ap3216cdev = container_of(cdev, struct ap3216c_dev, cdev);

	/* 初始化AP3216C */
	ap3216c_write_reg(ap3216cdev, AP3216C_SYSTEMCONG, 0x04);		/* 发送系统复位指令 */
	mdelay(50);														/* AP3216C复位最少需要10ms */
	ap3216c_write_reg(ap3216cdev, AP3216C_SYSTEMCONG, 0X03);		/* 开启 ALS、PS 和 IR 三个通道 */
	return 0;
}

/*
 * @description		: 从设备读取数据 
 * @param - filp 	: 要打开的设备文件
 * @param - buf 	: 返回给用户空间的数据缓冲区
 * @param - cnt 	: 要读取的数据长度
 * @param - off 	: 相对于文件首地址的偏移
 * @return 			: 读取的字节数，如果为负值，表示读取失败
 */
static ssize_t ap3216c_read(struct file *filp, char __user *buf, size_t cnt, loff_t *off)
{
	short data[3];
	long err = 0;

	struct cdev *cdev = filp->f_path.dentry->d_inode->i_cdev;
	struct ap3216c_dev *dev = container_of(cdev, struct ap3216c_dev, cdev);
	
	/* 读取传感器真实数据 */
	ap3216c_readdata(dev);

	data[0] = dev->ir;
	data[1] = dev->als;
	data[2] = dev->ps;
	/* 将数据拷贝给用户空间 */
	err = copy_to_user(buf, data, sizeof(data));
	return 0;
}

/*
 * @description		: 关闭/释放设备
 * @param - inode 	: 传递给驱动的inode
 * @param - filp 	: 要关闭的设备文件
 * @return 			: 0 成功
 */
static int ap3216c_release(struct inode *inode, struct file *filp)
{
	return 0;
}

/* AP3216C 字符设备操作函数集 */
static const struct file_operations ap3216c_ops = {
	.owner = THIS_MODULE,
	.open = ap3216c_open,
	.read = ap3216c_read,
	.release = ap3216c_release,
};

/*
 * @description     : i2c驱动的probe函数，当驱动与设备匹配以后此函数就会执行
 * @param - client  : i2c设备对象
 * @param - id      : i2c设备ID匹配项
 * @return          : 0 成功；其他负值 失败
 */
static int ap3216c_probe(struct i2c_client *client, const struct i2c_device_id *id)
{
	int ret;
	struct ap3216c_dev *ap3216cdev;
	
	/* 分配设备私有数据空间，使用内核设备资源管理器 devm_kzalloc，在驱动卸载时会自动释放 */
	ap3216cdev = devm_kzalloc(&client->dev, sizeof(*ap3216cdev), GFP_KERNEL);
	if(!ap3216cdev)
		return -ENOMEM;

	/* 🔑 步骤 1：初始化 regmap_config 配置参数 */
	ap3216cdev->regmap_config.reg_bits = 8;		/* AP3216C 的寄存器物理地址长度为 8bit */
	ap3216cdev->regmap_config.val_bits = 8;		/* 寄存器所代表的值的长度为 8bit */

	/* 🔑 步骤 2：初始化 I2C 接口对应的 Regmap */
	ap3216cdev->regmap = regmap_init_i2c(client, &ap3216cdev->regmap_config);
	if (IS_ERR(ap3216cdev->regmap)) {
		return  PTR_ERR(ap3216cdev->regmap);
	}	
		
	/* 注册字符设备驱动 */
	/* 1、创建设备号 */
	ret = alloc_chrdev_region(&ap3216cdev->devid, 0, AP3216C_CNT, AP3216C_NAME);
	if(ret < 0) {
		pr_err("%s Couldn't alloc_chrdev_region, ret=%d\n", AP3216C_NAME, ret);
		goto del_regmap;
	}

	/* 2、初始化cdev */
	ap3216cdev->cdev.owner = THIS_MODULE;
	cdev_init(&ap3216cdev->cdev, &ap3216c_ops);
	
	/* 3、添加一个cdev */
	ret = cdev_add(&ap3216cdev->cdev, ap3216cdev->devid, AP3216C_CNT);
	if(ret < 0) {
		goto del_unregister;
	}
	
	/* 4、创建类 */
	ap3216cdev->class = class_create(THIS_MODULE, AP3216C_NAME);
	if (IS_ERR(ap3216cdev->class)) {
		goto del_cdev;
	}

	/* 5、创建设备节点 */
	ap3216cdev->device = device_create(ap3216cdev->class, NULL, ap3216cdev->devid, NULL, AP3216C_NAME);
	if (IS_ERR(ap3216cdev->device)) {
		goto destroy_class;
	}
	ap3216cdev->client = client;
	
	/* 将设备私有数据指针保存到 I2C client 结构体中 */
	i2c_set_clientdata(client, ap3216cdev);

	return 0;

destroy_class:
	device_destroy(ap3216cdev->class, ap3216cdev->devid);
del_cdev:
	cdev_del(&ap3216cdev->cdev);
del_unregister:
	unregister_chrdev_region(ap3216cdev->devid, AP3216C_CNT);
del_regmap:
	/* 🔑 出错时释放 regmap 资源 */
	regmap_exit(ap3216cdev->regmap);
	return -EIO;
}

/*
 * @description     : i2c驱动的remove函数，移除i2c驱动的时候此函数会执行
 * @param - client 	: i2c设备对象
 * @return          : 0，成功
 */
static int ap3216c_remove(struct i2c_client *client)
{
	/* 从 I2C client 中获取保存的私有数据结构体 */
	struct ap3216c_dev *ap3216cdev = i2c_get_clientdata(client);
	
	/* 注销字符设备驱动 */
	/* 1、删除cdev */
	cdev_del(&ap3216cdev->cdev);
	/* 2、注销设备号 */
	unregister_chrdev_region(ap3216cdev->devid, AP3216C_CNT); 
	/* 3、注销设备 */
	device_destroy(ap3216cdev->class, ap3216cdev->devid);
	/* 4、注销类 */
	class_destroy(ap3216cdev->class); 
	
	/* 🔑 5、释放并销毁 regmap 实例 */
	regmap_exit(ap3216cdev->regmap);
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

/* i2c驱动结构体 */	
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
 * @param 		: 无
 * @return 		: 0 成功；其他 失败
 */
static int __init ap3216c_init(void)
{
	int ret = 0;

	/* 注册 I2C 驱动 */
	ret = i2c_add_driver(&ap3216c_driver);
	return ret;
}

/*
 * @description	: 驱动出口函数
 * @param 		: 无
 * @return 		: 无
 */
static void __exit ap3216c_exit(void)
{
	/* 注销 I2C 驱动 */
	i2c_del_driver(&ap3216c_driver);
}

module_init(ap3216c_init);
module_exit(ap3216c_exit);
MODULE_LICENSE("GPL");
MODULE_AUTHOR("ALIENTEK");
MODULE_INFO(intree, "Y");
