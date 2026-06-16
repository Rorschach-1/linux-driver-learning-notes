/*
 * ============================================================================
 * 【23_multitouch —— Linux 多点电容触摸屏驱动实验（Goodix GT9147）】
 * ============================================================================
 *
 * 一、GT9147 芯片简介
 * ──────────────────
 *   GT9147 是 Goodix（汇顶科技）推出的电容触摸控制芯片，常见于嵌入式 Linux 开发板。
 *   与 FocalTech FT5x06 系列不同，GT9147 的寄存器地址为 **16 位**（高字节在前），
 *   而 FT5x06 为 8 位。因此在 I2C 消息构建上需注意地址字节序。
 *
 *   本驱动同时适配 Goodix GT9xx 系列和 GT1xx 系列芯片：
 *   - GT9xx 系列（如 GT911、GT9147、GT928）：配置寄存器起始地址为 0x8047
 *   - GT1xx 系列（如 GT1151、GT1158）：配置寄存器起始地址为 0x8050
 *   驱动通过读取产品 ID（PID）自动判断并选择正确的配置基地址。
 *
 * 二、GT9147 芯片复位时序
 * ──────────────────────
 *   GT9147 的 I2C 从机地址可以通过复位时序中的 INT 引脚电平来选择：
 *   - INT 拉低后释放复位 → I2C 地址为 0x5D
 *   - INT 拉高后释放复位 → I2C 地址为 0x14
 *   正点原子开发板使用 0x5D（INT 低电平选择），即：
 *   1. 拉低 RESET，等待 ≥10ms
 *   2. 拉高 RESET（释放复位），等待 ≥10ms
 *   3. 拉低 INT 引脚，等待 ≥50ms
 *   4. 将 INT 引脚切换为输入模式（由芯片内部驱动中断信号）
 *
 * 三、GT9147 触摸数据格式
 * ─────────────────────
 *   触摸状态寄存器 0x814E：
 *   - Bit 7：Buffer Status (1 = 坐标数据已准备好可读)
 *   - Bit 3:0：当前检测到的触摸点数量 (0~5)
 *   
 *   读取完毕后，**必须向 0x814E 写入 0x00** 清除 Buffer Status，
 *   否则芯片不会更新下一次触摸数据。
 *
 *   每个触摸点占用 8 个字节（从 GT_TP1_REG = 0x814F 开始）：
 *   - Byte 0：Track ID (触摸点追踪 ID)
 *   - Byte 1~2：X 坐标 (低字节在前)
 *   - Byte 3~4：Y 坐标 (低字节在前)
 *   - Byte 5~6：触摸面积大小 (Size)
 *   - Byte 7：保留
 *
 * 四、与 FT5x06 驱动的异同
 * ──────────────────────
 *   【相同点】
 *   - 都使用 MT Protocol B (Slot-based) 上报多点触摸坐标
 *   - 都使用线程化中断 (devm_request_threaded_irq) 处理 I2C 读取
 *   - 都使用 I2C 子系统 (i2c_driver / i2c_transfer) 注册驱动并通信
 *
 *   【不同点】
 *   - GT9147 寄存器地址为 16 位（需发送 2 字节地址），FT5x06 为 8 位
 *   - GT9147 需要复杂的复位时序来选定 I2C 从机地址，FT5x06 复位较简单
 *   - GT9147 需要从芯片固件中读取分辨率和中断类型，FT5x06 通常硬编码
 *   - GT9147 没有硬件级别的按下/释放事件检测，仅报告触摸点数，释放靠 touch_num=0 判断
 *
 * ============================================================================
 */

#include <linux/module.h>
#include <linux/i2c.h>
#include <linux/regmap.h>
#include <linux/gpio/consumer.h>
#include <linux/of_irq.h>
#include <linux/interrupt.h>
#include <linux/input.h>
#include <linux/input/mt.h>		/* 🔑 多点触摸协议核心头文件 */
#include <linux/debugfs.h>
#include <linux/delay.h>
#include <linux/slab.h>
#include <linux/gpio.h>
#include <linux/of_gpio.h>
#include <linux/input/mt.h>
#include <linux/input/touchscreen.h>
#include <linux/i2c.h>
#include <asm/unaligned.h>		/* 🔑 提供 get_unaligned_le16() 等非对齐内存读取函数 */

/* ============== GT9147 寄存器地址定义（16 位寄存器） ============== */
#define GT_CTRL_REG 	        0X8040  /* GT9147 控制寄存器：用于软复位 (写 0x02) 和停止复位 (写 0x00)     */
#define GT_MODSW_REG 	        0X804D  /* GT9147 模式切换寄存器                                          */
#define GT_9xx_CFGS_REG 	        0X8047  /* GT9xx 系列配置起始地址寄存器 (GT911/GT9147/GT928 等)            */
#define GT_1xx_CFGS_REG 	        0X8050  /* GT1xx 系列配置起始地址寄存器 (GT1151/GT1158 等)                 */
#define GT_CHECK_REG 	        0X80FF  /* GT9147 校验和寄存器                                            */
#define GT_PID_REG 		        0X8140  /* GT9147 产品 ID 寄存器 (读取 4 字节 ASCII + 2 字节版本号)        */

#define GT_GSTID_REG 	        0X814E  /* 🔑 GT9147 触摸状态寄存器：Bit7=数据就绪, Bit3:0=触摸点数       */
#define GT_TP1_REG 		        0X814F  /* 第 1 个触摸点数据起始地址 (8 字节/点)                           */
#define GT_TP2_REG 		        0X8157	/* 第 2 个触摸点数据起始地址                                      */
#define GT_TP3_REG 		        0X815F  /* 第 3 个触摸点数据起始地址                                      */
#define GT_TP4_REG 		        0X8167  /* 第 4 个触摸点数据起始地址                                      */
#define GT_TP5_REG 		        0X816F	/* 第 5 个触摸点数据起始地址                                      */
#define MAX_SUPPORT_POINTS      5       /* 最多支持 5 点电容触摸                                          */

/*
 * GT9147 设备结构体
 * 包含触摸屏所需的 GPIO 信息、输入子系统设备指针和 I2C 客户端指针。
 */
struct gt9147_dev {
	int irq_pin, reset_pin;					/* 中断 INT 和复位 RESET 的 GPIO 编号            */
	int irqnum;								/* 解析得到的中断号                              */
	int irqtype;							/* 中断触发类型（从固件配置中读取）               */
	int max_x;								/* 触摸屏 X 轴最大坐标（从固件中读取）            */
	int max_y; 								/* 触摸屏 Y 轴最大坐标（从固件中读取）            */
	void *private_data;						/* 私有数据指针                                  */
	struct input_dev *input;				/* 🔑 指向 input 子系统设备实例                   */
	struct i2c_client *client;				/* 指向此设备对应的 I2C 客户端描述符              */

};
struct gt9147_dev gt9147;

/* 🔑 中断触发方式查找表：
 *    GT9147 固件配置字节中 Bit 1:0 表示中断模式：
 *    0 = 上升沿, 1 = 下降沿, 2 = 低电平, 3 = 高电平
 */
const u8 irq_table[] = {IRQ_TYPE_EDGE_RISING, IRQ_TYPE_EDGE_FALLING, IRQ_TYPE_LEVEL_LOW, IRQ_TYPE_LEVEL_HIGH};  /* 触发方式 */

/*
 * @description     : 复位 GT9147 触摸控制器
 * @param - client 	: I2C 客户端描述符
 * @param - dev     : GT9147 设备结构体指针
 * @return          : 0 成功; 其他负值 失败
 *
 * 🔑 复位时序说明：
 *   GT9147 的 I2C 从机地址由复位时序期间 INT 引脚的电平决定。
 *   正点原子开发板使用的地址为 0x5D，因此需要在 RESET 释放前将 INT 拉低。
 *   时序步骤：
 *   1) 拉低 RESET（复位状态）
 *   2) 拉高 RESET（释放复位）
 *   3) 拉低 INT 引脚（选择从机地址 0x5D）
 *   4) 等待 ≥50ms 让芯片完成初始化
 *   5) 将 INT 引脚设为输入模式（此后由芯片驱动中断信号）
 */
static int gt9147_ts_reset(struct i2c_client *client, struct gt9147_dev *dev)
{
	int ret = 0;

    /* 申请复位 GPIO 引脚 */
	if (gpio_is_valid(dev->reset_pin)) {  		
		/* 使用 devm_ 前缀 API 申请 GPIO，设备卸载时自动释放
		 * GPIOF_OUT_INIT_HIGH：初始化为输出高电平
		 */
		ret = devm_gpio_request_one(&client->dev,	
					dev->reset_pin, GPIOF_OUT_INIT_HIGH,
					"gt9147 reset");
		if (ret) {
			return ret;
		}
	}

    /* 申请中断 GPIO 引脚 */
	if (gpio_is_valid(dev->irq_pin)) {  		
		/* 同样使用 devm_ API 申请中断引脚，初始化为输出高电平 */
		ret = devm_gpio_request_one(&client->dev,	
					dev->irq_pin, GPIOF_OUT_INIT_HIGH,
					"gt9147 int");
		if (ret) {
			return ret;
		}
	}

    /* 🔑 GT9147 复位时序（严格按照芯片数据手册要求） */
    gpio_set_value(dev->reset_pin, 0); /* 第 1 步：拉低 RESET，进入复位状态 */
    msleep(10);                        /* 等待至少 10ms */
    gpio_set_value(dev->reset_pin, 1); /* 第 2 步：拉高 RESET，释放复位 */
    msleep(10);                        /* 等待至少 10ms */
    gpio_set_value(dev->irq_pin, 0);   /* 第 3 步：拉低 INT 引脚，选择 I2C 地址 0x5D */
    msleep(50);                        /* 第 4 步：等待 ≥50ms，让芯片完成内部初始化 */
    gpio_direction_input(dev->irq_pin); /* 第 5 步：将 INT 引脚切换为输入模式，
                                         * 此后中断信号由 GT9147 芯片内部驱动 */

	return 0;
}

/*
 * @description	: 从 GT9147 读取多个寄存器数据
 * @param - dev :  GT9147 设备结构指针
 * @param - reg :  要读取的寄存器起始地址（🔑 注意：GT9147 为 16 位寄存器地址）
 * @param - buf :  数据接收缓冲区
 * @param - len :  期望读取的字节数
 * @return 		:  0 成功; 其他负值 失败
 *
 * 🔑 与 FT5x06 的关键区别：
 *    FT5x06 的寄存器地址为 8 位（1 字节），而 GT9147 为 16 位（2 字节）。
 *    因此 msg[0] 中发送的地址长度为 2，且需要将 16 位地址拆分为高低两个字节。
 */
static int gt9147_read_regs(struct gt9147_dev *dev, u16 reg, u8 *buf, int len)
{
	int ret;
    u8 regdata[2];
	struct i2c_msg msg[2];
	struct i2c_client *client = (struct i2c_client *)dev->client;
    
    /* 🔑 将 16 位寄存器地址拆分为 2 字节（大端序：高字节在前） */
    regdata[0] = reg >> 8;      /* 寄存器地址高 8 位 */
    regdata[1] = reg & 0xFF;    /* 寄存器地址低 8 位 */

	/* msg[0]：发送要读取的寄存器起始地址（写操作，2 字节地址） */
	msg[0].addr = client->addr;			/* I2C 从机地址 */
	msg[0].flags = !I2C_M_RD;			/* 标记为写方向（发送寄存器地址） */
	msg[0].buf = &regdata[0];			/* 指向 2 字节寄存器地址数据 */
	msg[0].len = 2;						/* 🔑 地址长度 = 2 字节（16 位寄存器） */

	/* msg[1]：读取目标寄存器的数据 */
	msg[1].addr = client->addr;			/* I2C 从机地址 */
	msg[1].flags = I2C_M_RD;			/* 标记为读方向 */
	msg[1].buf = buf;					/* 数据接收缓冲区 */
	msg[1].len = len;					/* 要读取的数据长度 */

	/* 发起 I2C 传输：先发地址再读数据，共 2 条消息 */
	ret = i2c_transfer(client->adapter, msg, 2);
	if(ret == 2) {
		ret = 0;        /* 2 条消息全部成功 */
	} else {
		ret = -EREMOTEIO;   /* 传输失败 */
	}
	return ret;
}

/*
 * @description	: 向 GT9147 多个寄存器写入数据
 * @param - dev :  GT9147 设备结构指针
 * @param - reg :  要写入的寄存器起始地址（16 位）
 * @param - buf :  要写入的数据缓冲区
 * @param - len :  要写入的数据长度
 * @return 	    :  i2c_transfer 返回值
 *
 * 🔑 写入格式：[16位地址高字节] [16位地址低字节] [数据0] [数据1] ... [数据N]
 *    将地址和数据拼接到同一个 buf 中，一次 I2C 写入传输完成。
 */
static s32 gt9147_write_regs(struct gt9147_dev *dev, u16 reg, u8 *buf, u8 len)
{
	u8 b[256];
	struct i2c_msg msg;
	struct i2c_client *client = (struct i2c_client *)dev->client;
	
	b[0] = reg >> 8;			/* 寄存器地址高 8 位 */
    b[1] = reg & 0XFF;			/* 寄存器地址低 8 位 */
	memcpy(&b[2],buf,len);		/* 将要写入的数据追加到地址之后 */

	msg.addr = client->addr;	/* I2C 从机地址 */
	msg.flags = 0;				/* 标记为写数据 */

	msg.buf = b;				/* 指向拼接好的地址+数据缓冲区 */
	msg.len = len + 2;			/* 总长度 = 2 字节地址 + len 字节数据 */

	return i2c_transfer(client->adapter, &msg, 1);
}

/* ===================== 🔑 GT9147 中断处理函数 =====================
 *
 * ⚠️ 注意：此函数通过 devm_request_threaded_irq 注册为线程化中断处理函数，
 *   运行在内核线程上下文中，因此可以安全地调用 I2C 阻塞传输函数。
 *
 * 主要流程：
 * 1. 读取触摸状态寄存器 (0x814E)，获取当前触摸点数量。
 * 2. 如果有触摸点：读取第一个触摸点的坐标数据，通过 MT Protocol B 上报。
 * 3. 如果没有触摸点：上报触摸释放事件。
 * 4. 调用指针模拟函数兼容单点触摸，然后同步事件。
 * 5. 🔑 必须向 0x814E 写入 0x00 清除 Buffer Status，否则芯片不再更新数据！
 *
 * ⚠️ 关于单点触摸的说明：
 *   GT9147 没有像 FT5x06 那样为每个触摸点提供 Event Flag（按下/释放/接触），
 *   它仅通过触摸点数量来反映状态。这使得**精确追踪每个手指的独立按下和抬起**非常困难。
 *   因此，本驱动暂时仅实现了**单点触摸**的支持（只处理 id=0 的触摸点）。
 */
static irqreturn_t gt9147_irq_handler(int irq, void *dev_id)
{
    int touch_num = 0;
    int input_x, input_y;
    int id = 0;
    int ret = 0;
    u8 data;
    u8 touch_data[5];
    struct gt9147_dev *dev = dev_id;

    /* 第 1 步：读取触摸状态寄存器 GT_GSTID_REG (0x814E)
     *   Bit 7：Buffer Status (1 = 数据就绪)
     *   Bit 3:0：当前有效触摸点数量
     */
    ret = gt9147_read_regs(dev, GT_GSTID_REG, &data, 1);
    if (data == 0x00)  {     /* 没有触摸数据（数据未就绪），直接返回 */
        goto fail;
    } else {                 /* 解析触摸点数量 */
        touch_num = data & 0x0f;    /* 取低 4 位，即有效触摸点个数 */
    }

    /* 🔑 由于 GT9147 没有硬件级别的逐点按下/释放事件检测（不同于 FT5x06），
     * 因此难以精准追踪多个手指的独立状态变化。
     * 这里暂时仅实现单点触摸：只处理第一个触摸点 (id=0)。
     */
    if(touch_num) {         /* 有触摸点 → 单点触摸按下 */
        /* 读取第一个触摸点数据（GT_TP1_REG = 0x814F，读 5 字节） */
        gt9147_read_regs(dev, GT_TP1_REG, touch_data, 5);
        id = touch_data[0] & 0x0F;     /* 提取 Track ID（低 4 位） */
        if(id == 0) {
            /* 🔑 GT9147 坐标为小端序（低字节在前）：
             *   touch_data[1] = X 低 8 位, touch_data[2] = X 高 8 位
             *   touch_data[3] = Y 低 8 位, touch_data[4] = Y 高 8 位
             */
            input_x  = touch_data[1] | (touch_data[2] << 8);
            input_y  = touch_data[3] | (touch_data[4] << 8);

            /* 🔑 MT Protocol B 上报流程 */
            input_mt_slot(dev->input, id);                              /* 选定 Slot 0 */
		    input_mt_report_slot_state(dev->input, MT_TOOL_FINGER, true); /* 报告手指按下 */
		    input_report_abs(dev->input, ABS_MT_POSITION_X, input_x);   /* 上报 X 坐标 */
		    input_report_abs(dev->input, ABS_MT_POSITION_Y, input_y);   /* 上报 Y 坐标 */
        }
    } else if(touch_num == 0){                /* 触摸点数为 0 → 单点触摸释放 */
        input_mt_slot(dev->input, id);                                  /* 选定 Slot 0 */
        input_mt_report_slot_state(dev->input, MT_TOOL_FINGER, false);  /* 报告手指离开 */
    }

    /* 🔑 指针模拟仿真：将多点触摸事件自动映射为单点触摸事件 (ABS_X, ABS_Y, BTN_TOUCH)
     *    兼容仅支持单点触摸的老旧应用程序 */
	input_mt_report_pointer_emulation(dev->input, true);
    /* 同步事件包，通知用户空间本次触摸事件数据上报完毕 */
    input_sync(dev->input);

    /* 🔑 关键步骤：向 0x814E 写入 0x00 清除 Buffer Status 标志位
     *    如果不清除，GT9147 芯片会认为数据尚未被读取，不会更新下一次触摸数据！
     */
    data = 0x00;                /* 清零数据 */
    gt9147_write_regs(dev, GT_GSTID_REG, &data, 1);

fail:
	return IRQ_HANDLED;
}


/*
 * @description     : GT9147 中断初始化（申请线程化中断）
 * @param - client 	: I2C 客户端描述符
 * @param - dev     : GT9147 设备结构体指针
 * @return          : 0 成功; 其他负值 失败
 *
 * 🔑 中断触发方式来自 GT9147 固件配置中的 irqtype 字段，
 *    通过 irq_table[] 查找表转换为内核中断标志。
 */
static int gt9147_ts_irq(struct i2c_client *client, struct gt9147_dev *dev)
{
	int ret = 0;
	/* 🔑 申请线程化中断
	 *   - client->irq：中断号（由 I2C 框架从设备树解析）
	 *   - NULL：硬中断上半部为空（不在硬中断上下文中做任何事）
	 *   - gt9147_irq_handler：线程化下半部处理函数（可安全执行 I2C 阻塞操作）
	 *   - irq_table[dev->irqtype]：从固件中读取的中断触发方式
	 *   - IRQF_ONESHOT：执行线程化处理函数时保持中断屏蔽，防止重入
	 */
	ret = devm_request_threaded_irq(&client->dev, client->irq, NULL,
					gt9147_irq_handler, irq_table[dev->irqtype] | IRQF_ONESHOT,
					client->name, &gt9147);
	if (ret) {
		dev_err(&client->dev, "Unable to request touchscreen IRQ.\n");
		return ret;
	}

	return 0;
}

/*
 * @description     : 读取 GT9147 芯片固件信息（产品 ID、分辨率、中断类型）
 * @param - client 	: I2C 客户端描述符
 * @param - dev     : GT9147 设备结构体指针
 * @return          : 0 成功; 其他负值 失败
 *
 * 🔑 该函数完成以下关键工作：
 *   1. 读取产品 ID（4 字节 ASCII 字符串 + 2 字节固件版本号）
 *   2. 根据产品 ID 判断芯片系列，选择对应的配置寄存器基地址
 *   3. 从配置寄存器中读取屏幕分辨率 (max_x, max_y) 和中断触发类型 (irqtype)
 */
static int gt9147_read_firmware(struct i2c_client *client, struct gt9147_dev *dev)
{
	int ret = 0, version = 0;
	u16 id = 0;
	u8 data[7]={0};
	char id_str[5];

	/* 第 1 步：从 PID 寄存器 (0x8140) 读取 6 字节
	 *   前 4 字节为产品 ID 的 ASCII 字符串（如 "9147"、"1158"）
	 *   后 2 字节为固件版本号（小端序）
	 */
	ret = gt9147_read_regs(dev, GT_PID_REG, data, 6);
	if (ret) {
		dev_err(&client->dev, "Unable to read PID.\n");
		return ret;
	}

	/* 将前 4 字节拷贝为字符串，用于转换成数字 ID */
	memcpy(id_str, data, 4);
	id_str[4] = 0;
    if (kstrtou16(id_str, 10, &id))     /* 将 ASCII 产品 ID 转为 u16 数值 */
        id = 0x1001;                     /* 转换失败则使用默认值 */

	/* 提取固件版本号（小端序 16 位） */
	version = get_unaligned_le16(&data[4]);
	dev_info(&client->dev, "ID %d, version: %04x\n", id, version);

	/* 第 2 步：🔑 根据产品 ID 选择配置寄存器基地址
	 *   GT1xx 系列 (1151/1158/5663/5688) 的配置起始地址为 0x8050
	 *   GT9xx 系列 (如 9147) 的配置起始地址为 0x8047
	 */
	switch (id) {
    case 1151:
    case 1158:
    case 5663:
    case 5688:    /* GT1xx 系列：读取 0x8050 开始的配置信息 */
        ret = gt9147_read_regs(dev, GT_1xx_CFGS_REG, data, 7);  
		break;
    default:      /* GT9xx 系列（默认）：读取 0x8047 开始的配置信息 */
        ret = gt9147_read_regs(dev, GT_9xx_CFGS_REG, data, 7);
		break;
    }
	if (ret) {
		dev_err(&client->dev, "Unable to read Firmware.\n");
		return ret;
	}

	/* 第 3 步：解析固件配置数据
	 *   data[1] + (data[2] << 8) = X 轴最大坐标（屏幕宽度分辨率）
	 *   data[3] + (data[4] << 8) = Y 轴最大坐标（屏幕高度分辨率）
	 *   data[6] 的低 2 位 = 中断触发类型 (0=上升沿, 1=下降沿, 2=低电平, 3=高电平)
	 */
	dev->max_x = (data[2] << 8) + data[1];
	dev->max_y = (data[4] << 8) + data[3];
	dev->irqtype = data[6] & 0x3;
	printk("X_MAX: %d, Y_MAX: %d, TRIGGER: 0x%02x", dev->max_x, dev->max_y, dev->irqtype);

	return 0;
}

/* ===================== I2C 驱动 .probe 函数 =====================
 *
 * 当 I2C 总线上检测到与设备树 compatible = "goodix,gt9147" 匹配的设备时，
 * 内核会自动调用此函数进行设备初始化。
 *
 * 主要步骤：
 * 1. 从设备树获取 INT 和 RESET 引脚的 GPIO 编号
 * 2. 执行芯片硬件复位时序
 * 3. 通过 I2C 软复位芯片并读取固件配置（分辨率、中断类型）
 * 4. 🔑 配置并注册多点触摸 input 设备（MT Protocol B）
 * 5. 申请线程化中断
 */
int gt9147_probe(struct i2c_client *client, const struct i2c_device_id *id)
{
    u8 data, ret;
    gt9147.client = client;

 	/* 第 1 步：从设备树中获取中断和复位 GPIO 引脚编号 */
	gt9147.irq_pin = of_get_named_gpio(client->dev.of_node, "interrupt-gpios", 0);
	gt9147.reset_pin = of_get_named_gpio(client->dev.of_node, "reset-gpios", 0);

	/* 第 2 步：执行硬件复位时序 */
	ret = gt9147_ts_reset(client, &gt9147);
	if(ret < 0) {
		goto fail;
    }

    /* 第 3 步：初始化 GT9147 芯片（I2C 软复位 + 读取固件配置） */

    /* 3.1 写入 0x02 到控制寄存器，执行软复位 */
    data = 0x02;
    gt9147_write_regs(&gt9147, GT_CTRL_REG, &data, 1); /* 软复位 */
    mdelay(100);

    /* 3.2 写入 0x00 到控制寄存器，停止软复位，进入正常工作模式 */
    data = 0x0;
    gt9147_write_regs(&gt9147, GT_CTRL_REG, &data, 1); /* 停止软复位 */
    mdelay(100);
	
    
    /* 3.3 🔑 读取固件信息：获取屏幕分辨率和中断触发类型
     *     这些参数会在后续的 input_set_abs_params 中使用
     */
	ret = gt9147_read_firmware(client, &gt9147);
	if(ret != 0) {
		printk("Fail !!! check !!\r\n");
		goto fail;
    }
	
    /* 第 4 步：🔑 核心 —— 配置并注册多点触摸 input 输入设备 */

    /* 4.1 分配 input_dev 结构体内存（devm_ 版本自动管理生命周期） */
	gt9147.input = devm_input_allocate_device(&client->dev);
	if (!gt9147.input) {
		ret = -ENOMEM;
		goto fail;
	}
	gt9147.input->name = client->name;          /* 设备名称 */
	gt9147.input->id.bustype = BUS_I2C;         /* 总线类型为 I2C */
	gt9147.input->dev.parent = &client->dev;    /* 父设备 */

	/* 4.2 声明该输入设备可以产生的事件类型 */
	__set_bit(EV_KEY, gt9147.input->evbit);     /* 按键事件 */
	__set_bit(EV_ABS, gt9147.input->evbit);     /* 绝对坐标事件 */
	__set_bit(BTN_TOUCH, gt9147.input->keybit); /* 触摸按键 */

	/* 4.3 🔑 设置绝对坐标的有效范围（从固件中读取的 max_x 和 max_y）
	 *   ABS_X / ABS_Y               : 单点触摸兼容坐标范围
	 *   ABS_MT_POSITION_X / Y       : 多点触摸 Protocol B 坐标范围
	 */
	input_set_abs_params(gt9147.input, ABS_X, 0, gt9147.max_x, 0, 0);
	input_set_abs_params(gt9147.input, ABS_Y, 0, gt9147.max_y, 0, 0);
	input_set_abs_params(gt9147.input, ABS_MT_POSITION_X,0, gt9147.max_x, 0, 0);
	input_set_abs_params(gt9147.input, ABS_MT_POSITION_Y,0, gt9147.max_y, 0, 0);	     

	/* 4.4 🔑 初始化 MT Protocol B 的 Slot 管理
	 *   MAX_SUPPORT_POINTS = 5：最多支持 5 个触摸点
	 *   第三个参数为 0：不使用特殊标志
	 */
	ret = input_mt_init_slots(gt9147.input, MAX_SUPPORT_POINTS, 0);
	if (ret) {
		goto fail;
	}

	/* 4.5 向内核注册 input 设备 */
	ret = input_register_device(gt9147.input);
	if (ret)
		goto fail;

    /* 第 5 步：初始化中断（放在最后，确保所有硬件和 input 设备都已就绪） */
	ret = gt9147_ts_irq(client, &gt9147);
	if(ret < 0) {
		goto fail;
	}
    return 0;

fail:
	return ret;
}

/*
 * @description     : I2C 驱动的 remove 函数
 *                    移除 I2C 驱动（rmmod）时此函数会被内核自动调用。
 * @param - client 	: I2C 客户端描述符
 * @return          : 0 成功
 */
int gt9147_remove(struct i2c_client *client)
{
    /* 注销 input 输入设备 */
    input_unregister_device(gt9147.input);
    return 0;
}

/*
 *  传统 I2C 设备 ID 匹配表
 *  用于非设备树方式下的驱动与设备匹配。
 */ 
const struct i2c_device_id gt9147_id_table[] = {
	{ "goodix,gt9147", 0, },
    { /* sentinel（哨兵/终止标志） */ }
};

/*
 * 设备树匹配表 (of_match_table)
 * 🔑 compatible 属性值必须与设备树中定义的 compatible = "goodix,gt9147" 完全一致。
 *    当 I2C 总线扫描到匹配的设备节点时，会调用上方的 gt9147_probe 函数。
 */
const struct of_device_id gt9147_of_match_table[] = {
    {.compatible = "goodix,gt9147" },
    { /* sentinel（哨兵/终止标志） */ }
};

/* I2C 驱动结构体
 * 🔑 将所有驱动信息（名称、匹配表、probe/remove 函数）打包在一起，
 *    通过 module_i2c_driver 宏自动注册到 I2C 子系统。
 */	
struct i2c_driver gt9147_i2c_driver = {
    .driver = {
        .name  = "gt9147",                          /* 驱动名称 */
        .owner = THIS_MODULE,                       /* 所属模块 */
        .of_match_table = gt9147_of_match_table,    /* 设备树匹配表 */
    },
    .id_table = gt9147_id_table,    /* 传统匹配表 */
    .probe  = gt9147_probe,         /* 设备匹配成功后的初始化函数 */
    .remove = gt9147_remove,        /* 驱动卸载时的清理函数 */
};

/* 🔑 module_i2c_driver 宏：
 *   自动展开为 module_init + module_exit 函数，
 *   在其中分别调用 i2c_add_driver 和 i2c_del_driver，
 *   简化了驱动入口/出口的编写。
 */
module_i2c_driver(gt9147_i2c_driver);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("zuozhongkai");


