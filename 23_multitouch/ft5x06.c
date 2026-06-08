/*
 * ============================================================================
 * 【23_multitouch —— Linux 多点电容触摸屏驱动实验（FocalTech FT5x06）】
 * ============================================================================
 *
 * 一、多点触摸 (Multi-touch, MT) 协议基础
 * ───────────────────────────────────────
 *   在单点触摸时代，我们只需上报 `ABS_X` 和 `ABS_Y` 坐标以及 `BTN_TOUCH` 状态。
 *   随着多指触控屏的普及，Linux 引入了 **MT 多点触摸协议**。该协议有两种实现方式：
 *   
 *   1) 【Protocol A (无状态/匿名协议)】：
 *      · 每次触摸事件发生时，驱动将屏幕上所有的触控点信息一次性全部上报。
 *      · 缺点是数据包巨大，且无法追踪触控点轨迹（内核不知道这一次的触控点 A 是上一次的哪一个）。
 *   2) 🔑 【Protocol B (有状态/槽协议 Slot-based)】：
 *      · 本实验所使用的协议！它由内核维护一个名为 **Slot（插槽）** 的概念。
 *      · 每一个活跃的触控点对应一个唯一的 Slot。
 *      · 驱动仅在触控点的坐标、状态发生改变时，通过 Slot 进行增量上报。
 *      · 这样，内核可以精确追踪每一个手指的移动轨迹。
 *
 * 二、Protocol B 核心 API 与上报流程
 * ─────────────────────────────────
 *   1) 初始化 Slots：
 *      `input_mt_init_slots(struct input_dev *dev, unsigned int num_slots, unsigned int flags)`
 *      指定最大支持的多点触摸点数（如 5 点）。
 *   2) 选择 Slot：
 *      `input_mt_slot(struct input_dev *dev, int slot)`
 *      告诉内核“后续的数据属于编号为 slot 的手指”。
 *   3) 上报 Slot 触控状态：
 *      `input_mt_report_slot_state(struct input_dev *dev, unsigned int tool_use, bool active)`
 *      设置触控点状态，`active` 为 `true` 表示手指按下，`false` 表示手指离开。
 *   4) 上报绝对坐标值：
 *      `input_report_abs(struct input_dev *dev, ABS_MT_POSITION_X, x)`
 *      `input_report_abs(struct input_dev *dev, ABS_MT_POSITION_Y, y)`
 *   5) 🔑 单点触摸兼容仿真：
 *      `input_mt_report_pointer_emulation(struct input_dev *dev, bool use_count)`
 *      多点触摸事件上报完毕后，调用此函数可以**自动生成**传统的单点触摸事件（如 `ABS_X`, `ABS_Y`, `BTN_TOUCH`）。
 *      这样，即使是只支持单点触控的老应用程序也能够正常在此屏幕上运行。
 *   6) 同步事件：`input_sync()`。
 *
 * 三、为什么使用线程化中断 (Threaded IRQ)？
 * ─────────────────────────────────────
 *   · 触摸屏发生触摸时，会通过硬中断引脚（INT）打断 CPU。
 *   · 但在硬中断服务程序（ISR）中，我们必须通过 **I2C 协议** 读取 FT5x06 芯片内大量的坐标寄存器。
 *   · I2C 传输本质上是慢速 I/O，且其底层的传输函数（如 `i2c_transfer`）在等待硬件响应时会发生**睡眠/阻塞**。
 *   · 🔑 Linux 规定：**硬中断上下文绝对不允许发生睡眠**！
 *   · 解决方案：使用 **线程化中断 (Threaded IRQ)**：
 *     `devm_request_threaded_irq(..., NULL, handler_fn, ...)`
 *     - 当 INT 触发时，内核会自动将其放入一个专用的内核工作线程中去执行 `handler_fn`。
 *     - 在线程上下文中，执行 I2C 读取和阻塞等待是完全合法的。
 *
 * 四、FT5x06 寄存器数据解析
 * ────────────────────────
 *   FT5x06 发生触摸后，我们从其状态寄存器 `0x02` 开始连续读取 29 字节（5 点 x 6 字节/点 + 偏移量）。
 *   每个触控点的寄存器数据格式：
 *   · 字节 0 的高 2 位 (Bit 7:6) 表示 Event Flag：0 代表按下，1 代表释放，2 代表接触。
 *   · 字节 0 的低 4 位与字节 1 组合成 12 位的 Y 轴坐标（本屏幕方向与芯片内部方向相反，故读出的 Y 实为 X）。
 *   · 字节 2 的高 4 位 (Bit 7:4) 表示 Touch ID (0 ~ 4)，用于唯一绑定 Slot 索引；低 4 位与字节 3 组合成 X 轴坐标（实为 Y）。
 *
 * ============================================================================
 */

#include <linux/module.h>
#include <linux/ratelimit.h>
#include <linux/interrupt.h>
#include <linux/input.h>
#include <linux/i2c.h>
#include <linux/uaccess.h>
#include <linux/delay.h>
#include <linux/debugfs.h>
#include <linux/slab.h>
#include <linux/gpio.h>
#include <linux/of_gpio.h>
#include <linux/input/mt.h> /* 🔑 引入 Linux 多点触摸核心头文件 */
#include <linux/input/touchscreen.h>
#include <linux/input/edt-ft5x06.h>

/***************************************************************
Copyright © ALIENTEK Co., Ltd. 1998-2029. All rights reserved.
文件名		: ft5x06.c
作者	  	: 左忠凯
版本	   	: V1.0
描述	   	: FT5X06，包括 FT5206、FT5426 等触摸屏驱动程序
其他	   	: 无
论坛 	   	: www.openedv.com
日志	   	: 初版V1.0 2019/12/23 左忠凯创建
***************************************************************/

#define MAX_SUPPORT_POINTS		5			/* 5 点电容触摸 */
#define TOUCH_EVENT_DOWN		0x00		/* 手指按下事件 */
#define TOUCH_EVENT_UP			0x01		/* 手指抬起/释放事件 */
#define TOUCH_EVENT_ON			0x02		/* 手指接触且没有移动事件 */
#define TOUCH_EVENT_RESERVED	0x03		/* 无效/保留事件 */

/* FT5X06 寄存器相关宏定义 */
#define FT5X06_TD_STATUS_REG	0X02		/* 触摸点状态寄存器地址 */
#define FT5x06_DEVICE_MODE_REG	0X00 		/* 设备模式寄存器 */
#define FT5426_IDG_MODE_REG		0XA4		/* 中断工作模式寄存器 */
#define FT5X06_READLEN			29			/* 一次性连续读取的寄存器字节数 */

/* ft5x06 设备结构体 */
struct ft5x06_dev {
	struct device_node	*nd; 				/* 设备树节点 */
	int irq_pin, reset_pin;					/* 中断 INT 与复位 RESET 对应的 GPIO 编号 */
	int irqnum;								/* 解析出的中断号 */
	void *private_data;						/* 私有数据（存放 i2c_client） */
	struct input_dev *input;				/* 🔑 指向输入子系统设备 */
	struct i2c_client *client;				/* 指向 I2C 客户端描述体 */
};

static struct ft5x06_dev ft5x06;

/*
 * @description     : 硬件复位 FT5X06 触摸控制芯片
 * @param - client 	: I2C 客户端描述符
 * @param - dev		: ft5x06 设备结构体指针
 * @return          : 0 成功; 其他负值 失败
 */
static int ft5x06_ts_reset(struct i2c_client *client, struct ft5x06_dev *dev)
{
	int ret = 0;

	if (gpio_is_valid(dev->reset_pin)) {  		/* 校验复位引脚有效性 */
		/* 🔑 使用 devm_ 前缀的 API 申请引脚：
		 *    该 API 与设备生命周期绑定，卸载驱动时内核会自动帮我们释放该 GPIO，无需手动调用 gpio_free！
		 *    GPIOF_OUT_INIT_LOW 初始化输出为低电平（拉低复位引脚）。
		 */
		ret = devm_gpio_request_one(&client->dev,	
					dev->reset_pin, GPIOF_OUT_INIT_LOW,
					"edt-ft5x06 reset");
		if (ret) {
			return ret;
		}

		msleep(5);
		gpio_set_value(dev->reset_pin, 1);	/* 停止复位（拉高复位引脚） */
		msleep(300);						/* 手册要求复位后至少等待 300ms 才能开始通信 */
	}

	return 0;
}

/*
 * @description	: 从 FT5X06 读取多个寄存器数据
 * @param - dev	: ft5x06 设备结构指针
 * @param - reg	: 要读取的起始寄存器地址
 * @param - val	: 数据接收缓冲区指针
 * @param - len	: 期望读取的寄存器个数
 * @return 		: 0 成功; 其他负值 失败
 */
static int ft5x06_read_regs(struct ft5x06_dev *dev, u8 reg, void *val, int len)
{
	int ret;
	struct i2c_msg msg[2];
	struct i2c_client *client = (struct i2c_client *)dev->client;

	/* msg[0]：写入要读取的寄存器首地址 */
	msg[0].addr = client->addr;			
	msg[0].flags = 0;					
	msg[0].buf = &reg;					
	msg[0].len = 1;						

	/* msg[1]：读取连续寄存器的数据 */
	msg[1].addr = client->addr;			
	msg[1].flags = I2C_M_RD;			
	msg[1].buf = val;					
	msg[1].len = len;					

	ret = i2c_transfer(client->adapter, msg, 2);
	if(ret == 2) {
		ret = 0;
	} else {
		ret = -EREMOTEIO;
	}
	return ret;
}

/*
 * @description	: 向 ft5x06 多个寄存器写入数据
 */
static int ft5x06_write_regs(struct ft5x06_dev *dev, u8 reg, u8 *buf, u8 len)
{
	u8 b[256];
	struct i2c_msg msg;
	struct i2c_client *client = (struct i2c_client *)dev->client;
	
	b[0] = reg;					
	memcpy(&b[1], buf, len);		
		
	msg.addr = client->addr;	
	msg.flags = 0;				

	msg.buf = b;				
	msg.len = len + 1;			

	return i2c_transfer(client->adapter, &msg, 1);
}

/*
 * @description	: 向 ft5x06 指定寄存器写入单个字节值
 */
static void ft5x06_write_reg(struct ft5x06_dev *dev, u8 reg, u8 data)
{
	u8 buf = data;
	ft5x06_write_regs(dev, reg, &buf, 1);
}

/* ===================== 🔑 FT5X06 中断处理函数 =====================
 *
 * ⚠️ 注意：由于在 probe 中通过 devm_request_threaded_irq 注册为线程化中断，
 *   此函数会在专用的内核线程上下文中运行。函数中可直接调用涉及睡眠的 I2C 传输 API。
 *
 * 主要任务：
 * 1. 一次性读取 29 字节的触控坐标寄存器。
 * 2. 循环解析 5 个触控点的状态（Event Flag）、ID 和 X/Y 坐标。
 * 3. 🔑 调用多点触摸协议 API 进行触控点事件上报（Protocol B）。
 * 4. 🔑 调用指针模拟仿真 API 兼容老旧的单点触摸系统。
 * 5. 发送 `input_sync` 进行同步。
 */
static irqreturn_t ft5x06_handler(int irq, void *dev_id)
{
	struct ft5x06_dev *multidata = dev_id;
	u8 rdbuf[29];
	int i, type, x, y, id;
	int offset, tplen;
	int ret;
	bool down;

	offset = 1; 	/* 0x02 状态寄存器之后的第一个触控点寄存器偏移 (0x03 寄存器) */
	tplen = 6;		/* 芯片中每个触控点占用 6 个寄存器记录坐标和状态 */

	memset(rdbuf, 0, sizeof(rdbuf));		

	/* 🔑 一次性读取 29 个寄存器的数据，避免重复寻址，提高 I2C 传输效率 */
	ret = ft5x06_read_regs(multidata, FT5X06_TD_STATUS_REG, rdbuf, FT5X06_READLEN);
	if (ret) {
		goto fail;
	}

	/* 循环上报最大支持的 5 个触摸点数据 */
	for (i = 0; i < MAX_SUPPORT_POINTS; i++) {
		/* 指向当前触摸点数据的起始地址 */
		u8 *buf = &rdbuf[i * tplen + offset];

		/* 🔑 数据解析原理（以 TOUCH1 寄存器为例）：
		 *   - TOUCH1_XH (地址 0X03)：
		 *     · Bit 7:6 -> Event Flag (0: 按下, 1: 释放, 2: 接触, 3: 无事件)
		 *     · Bit 3:0 -> X 轴坐标的第 11~8 位 (高 4 位)
		 *   - TOUCH1_XL (地址 0X04)：
		 *     · Bit 7:0 -> X 轴坐标的第 7~0 位 (低 8 位)
		 *   - TOUCH1_YH (地址 0X05)：
		 *     · Bit 7:4 -> Touch ID (触摸 ID，表示该点在当前多点触控中的序列 ID)
		 *     · Bit 3:0 -> Y 轴坐标的第 11~8 位 (高 4 位)
		 *   - TOUCH1_YL (地址 0X06)：
		 *     · Bit 7:0 -> Y 轴坐标的第 7~0 位 (低 8 位)
		 */
		type = buf[0] >> 6;     /* 提取事件标志位 */
		if (type == TOUCH_EVENT_RESERVED)
			continue; /* 若无事件，直接跳过当前触摸点 */
 
		/* ⚠️ 注意：由于触摸屏安装物理方向与芯片内部方向相反，
		 *    此处读出的 X 轴寄存器值实际对应屏幕的 Y 坐标，Y 轴寄存器值对应 X 坐标。
		 */
		x = ((buf[2] << 8) | buf[3]) & 0x0fff; /* 组合 12 位坐标数据 */
		y = ((buf[0] << 8) | buf[1]) & 0x0fff;
		
		/* 提取 Touch ID（作为插槽 Slot 索引） */
		id = (buf[2] >> 4) & 0x0f;
		
		/* 手指按下状态判定：只要不是释放事件，就代表手指仍然接触着屏幕 */
		down = (type != TOUCH_EVENT_UP);

		/* 🔑 步骤 1：通过 Slot 索引选定要更新的插槽 */
		input_mt_slot(multidata->input, id);
		
		/* 🔑 步骤 2：上报当前 Slot 状态 (按下或抬起) */
		input_mt_report_slot_state(multidata->input, MT_TOOL_FINGER, down);

		if (!down)
			continue; /* 如果手指抬起，只汇报状态即可，后续坐标无需更新 */

		/* 🔑 步骤 3：手指处于按下状态，汇报当前 Slot 对应的绝对坐标值 */
		input_report_abs(multidata->input, ABS_MT_POSITION_X, x);
		input_report_abs(multidata->input, ABS_MT_POSITION_Y, y);
	}

	/* 🔑 步骤 4：多点触摸事件全部汇报完毕后，调用指针模拟接口
	 *    自动将多点触摸事件映射转换为单点触摸 `ABS_X`, `ABS_Y`, `BTN_TOUCH` 等事件，
	 *    提供向后兼容老应用程序的能力。
	 */
	input_mt_report_pointer_emulation(multidata->input, true);
	
	/* 🔑 步骤 5：完成一包触控事件并同步上报 */
	input_sync(multidata->input);

fail:
	return IRQ_HANDLED;
}

/*
 * @description     : FT5x06 中断引脚申请与线程化中断申请
 */
static int ft5x06_ts_irq(struct i2c_client *client, struct ft5x06_dev *dev)
{
	int ret = 0;

	/* 1. 申请硬中断 INT 对应的 GPIO 引脚 */
	if (gpio_is_valid(dev->irq_pin)) {
		ret = devm_gpio_request_one(&client->dev, dev->irq_pin,
					GPIOF_IN, "edt-ft5x06 irq");
		if (ret) {
			dev_err(&client->dev,
				"Failed to request GPIO %d, error %d\n",
				dev->irq_pin, ret);
			return ret;
		}
	}

	/* 2. 🔑 申请线程化中断
	 *   - 第一个参数：设备结构设备指针
	 *   - 第二个参数：中断号 (由 I2C 框架解析完毕保存在 client->irq 中)
	 *   - 第三个参数：硬中断上半部服务函数。由于是在线程中执行，这里直接传 NULL。
	 *   - 第四个参数：硬中断下半部服务函数 (这里为线程化的 ft5x06_handler，可被阻塞和调度)。
	 *   - 第五个参数：触发条件。配置为下降沿触发且执行时将硬中断屏蔽 (IRQF_ONESHOT)。
	 */
	ret = devm_request_threaded_irq(&client->dev, client->irq, NULL,
					ft5x06_handler, IRQF_TRIGGER_FALLING | IRQF_ONESHOT,
					client->name, &ft5x06);
	if (ret) {
		dev_err(&client->dev, "Unable to request touchscreen IRQ.\n");
		return ret;
	}

	return 0;
}

/* ===================== I2C 驱动 .probe 函数 =====================
 *
 * 1. 从设备树属性中解析 INT 和 RESET 的引脚编号。
 * 2. 对芯片复位并初始化中断引脚与线程化服务。
 * 3. 🔑 配置多点触摸 input_dev 参数，初始化 slots 缓存以启用 Protocol B。
 * 4. 注册多点输入设备。
 */
static int ft5x06_ts_probe(struct i2c_client *client, const struct i2c_device_id *id)
{
	int ret = 0;

	ft5x06.client = client;

	/* 1. 从设备树节点中获取中断引脚 and 复位引脚的 GPIO 编号 */
	ft5x06.irq_pin = of_get_named_gpio(client->dev.of_node, "interrupt-gpios", 0);
	ft5x06.reset_pin = of_get_named_gpio(client->dev.of_node, "reset-gpios", 0);

	/* 2. 硬件复位芯片 */
	ret = ft5x06_ts_reset(client, &ft5x06);
	if(ret < 0) {
		goto fail;
	}

	/* 3. 线程化中断初始化 */
	ret = ft5x06_ts_irq(client, &ft5x06);
	if(ret < 0) {
		goto fail;
	}

	/* 4. 初始化 FT5X06 芯片工作模式 */
	ft5x06_write_reg(&ft5x06, FT5x06_DEVICE_MODE_REG, 0); 	/* 写入 0：进入正常工作模式 */
	ft5x06_write_reg(&ft5x06, FT5426_IDG_MODE_REG, 1); 		/* 写入 1：配置为触摸产生中断电平信号 */

	/* 5. 🔑 核心：多点触摸输入设备注册 */
	/* 5.1 分配 input_dev 内存空间 */
	ft5x06.input = devm_input_allocate_device(&client->dev);
	if (!ft5x06.input) {
		ret = -ENOMEM;
		goto fail;
	}
	ft5x06.input->name = client->name;
	ft5x06.input->id.bustype = BUS_I2C;
	ft5x06.input->dev.parent = &client->dev;

	/* 5.2 声明产生事件类型：按键事件（EV_KEY）、绝对位移事件（EV_ABS） */
	__set_bit(EV_KEY, ft5x06.input->evbit);
	__set_bit(EV_ABS, ft5x06.input->evbit);
	
	/* 声明产生触摸键值：BTN_TOUCH */
	__set_bit(BTN_TOUCH, ft5x06.input->keybit);

	/* 5.3 🔑 声明并设定多点触控和单点绝对坐标的有效量程
	 *   本实验屏幕的分辨率是 1024 * 600。
	 *   ABS_X / ABS_Y               : 用于兼容单点触摸的分辨率限制。
	 *   ABS_MT_POSITION_X / Y       : 🔑 多点绝对触控的位置限制。
	 */
	input_set_abs_params(ft5x06.input, ABS_X, 0, 1024, 0, 0);
	input_set_abs_params(ft5x06.input, ABS_Y, 0, 600, 0, 0);
	input_set_abs_params(ft5x06.input, ABS_MT_POSITION_X, 0, 1024, 0, 0);
	input_set_abs_params(ft5x06.input, ABS_MT_POSITION_Y, 0, 600, 0, 0);	     
	
	/* 5.4 🔑 核心步骤：初始化 Protocol B 插槽 Slots 缓存管理
	 *   - 参数二：支持的最大触摸点数 (MAX_SUPPORT_POINTS = 5)
	 *   - 参数三：标记参数。0 表示没有特殊要求。
	 */
	ret = input_mt_init_slots(ft5x06.input, MAX_SUPPORT_POINTS, 0);
	if (ret) {
		goto fail;
	}

	/* 5.5 向系统注册输入设备 */
	ret = input_register_device(ft5x06.input);
	if (ret)
		goto fail;

	return 0;

fail:
	return ret;
}

/* ===================== I2C 驱动 .remove 函数 ===================== */
static int ft5x06_ts_remove(struct i2c_client *client)
{	
	/* 注销输入设备 */
	input_unregister_device(ft5x06.input);
	return 0;
}

/* 传统匹配表 */ 
static const struct i2c_device_id ft5x06_ts_id[] = {
	{ "edt-ft5206", 0, },
	{ "edt-ft5426", 0, },
	{ /* sentinel */ }
};

/* 设备树匹配表
 * compatible 值必须与设备树节点一致（如 edt,edt-ft5426）。
 */
static const struct of_device_id ft5x06_of_match[] = {
	{ .compatible = "edt,edt-ft5206", },
	{ .compatible = "edt,edt-ft5426", },
	{ /* sentinel */ }
};

/* I2C 驱动描述结构体 */	
static struct i2c_driver ft5x06_ts_driver = {
	.driver = {
		.owner = THIS_MODULE,
		.name = "edt_ft5x06",
		.of_match_table = of_match_ptr(ft5x06_of_match),
	},
	.id_table = ft5x06_ts_id,
	.probe    = ft5x06_ts_probe,
	.remove   = ft5x06_ts_remove,
};

/* 驱动入口 */
static int __init ft5x06_init(void)
{
	return i2c_add_driver(&ft5x06_ts_driver);
}

/* 驱动出口 */
static void __exit ft5x06_exit(void)
{
	i2c_del_driver(&ft5x06_ts_driver);
}

module_init(ft5x06_init);
module_exit(ft5x06_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("zuozhongkai");
