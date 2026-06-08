/*
 * ============================================================================
 * 【20_input —— Linux 输入子系统按键驱动实验】
 * ============================================================================
 *
 * 一、什么是 Linux 输入子系统（Input Subsystem）？
 * ──────────────────────────────────────────
 *   在前面编写按键、LED、蜂鸣器等驱动时，我们都必须自己定义文件操作函数集 `struct file_operations`，
 *   实现其中的 `open`、`read`、`write` 等接口，并手动调用字符设备注册 API。
 *
 *   如果对于键盘、鼠标、触摸屏等所有输入设备都这样写，会导致用户空间的应用程序接口非常混乱（例如，
 *   读按键要用一套自定结构，读鼠标又要用另一套）。
 *
 *   Linux 内核为此引入了 **输入子系统（Input Subsystem）**，它是一个统一的驱动框架：
 *   1) 🔑 **统一的事件数据结构**：内核向应用层输出的所有输入事件都打包为标准的 `struct input_event` 结构体。
 *   2) **分层设计**：
 *      · 【设备驱动层 (Drivers)】：与硬件直接交互（如本文件），获取按键按下/松开等硬件状态，并上报。
 *      · 【输入核心层 (Input Core)】：提供驱动注册接口，接收驱动层上报的事件，并分发给事件处理层。
 *      · 【事件处理层 (Handlers)】：与应用层交互。最常用的是 `evdev`（事件设备），它会在 `/dev/input/`
 *                               目录下自动创建 `event0`, `event1`... 等节点。
 *   3) 🔑 **无需编写 file_operations**：
 *      驱动开发者只需要负责申请 `struct input_dev`，设置它能产生哪些事件（EV_KEY等）、能产生哪些按键
 *      （KEY_0等），然后向内核注册即可。读写、阻塞、多路复用等文件操作逻辑全由内核 `evdev` 统一实现！
 *
 * 二、事件类型与事件值
 * ──────────────────
 *   常见事件类型（type）：
 *   · EV_KEY ：按键/按钮事件（常用）。
 *   · EV_REL ：相对坐标事件（如鼠标移动）。
 *   · EV_ABS ：绝对坐标事件（如触摸屏）。
 *   · EV_REP ：重复事件（支持按键长按自动连发）。
 *
 *   常见事件值（value）：
 *   · 1 ：按键按下。
 *   · 0 ：按键松开。
 *   · 2 ：按键长按（连发）。
 *
 * 三、本驱动工作流程
 * ──────────────────
 *   1) `keyinput_init` (加载) -> 获取设备树 GPIO 节点与中断号 -> 申请中断 -> 初始化消抖定时器。
 *   2) `input_allocate_device()` 申请 `struct input_dev` 实例。
 *   3) 配置输入设备：声明产生 `EV_KEY` (按键) 和 `EV_REP` (重复) 事件，并绑定按键码 `KEY_0`。
 *   4) `input_register_device()` 注册输入设备，系统自动在 `/dev/input/` 下创建 event 节点。
 *   5) 硬件按键按下 -> 中断触发 -> `key0_handler()` 开启 10ms 消抖定时器。
 *   6) 定时器超时 -> `timer_function()` 再次读取 GPIO 确定状态：
 *      · 🔑 按下：调用 `input_report_key(..., KEY_0, 1)` 上报按下事件。
 *      · 🔑 松开：调用 `input_report_key(..., KEY_0, 0)` 上报松开事件。
 *      · 🔑 调用 `input_sync()` 发送同步信号，通知系统这一包事件数据已上报完毕。
 *   7) `keyinput_exit` (卸载) -> 删除定时器 -> 释放中断 -> `input_unregister_device()` & `input_free_device()`。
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
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_gpio.h>
#include <linux/input.h> /* 🔑 引入 Linux 输入子系统头文件 */
#include <linux/semaphore.h>
#include <linux/timer.h>
#include <linux/of_irq.h>
#include <linux/irq.h>
#include <asm/mach/map.h>
#include <asm/uaccess.h>
#include <asm/io.h>

/***************************************************************
Copyright © ALIENTEK Co., Ltd. 1998-2029. All rights reserved.
文件名		: keyinput.c
作者	  	: 左忠凯
版本	   	: V1.0
描述	   	: Linux 按键 input 子系统驱动实验
其他	   	: 无
论坛 	   	: www.openedv.com
日志	   	: 初版V1.0 2019/8/21 左忠凯创建
***************************************************************/

#define KEYINPUT_CNT		1			/* 设备号个数 */
#define KEYINPUT_NAME		"keyinput"	/* 驱动名称 */
#define KEY0VALUE			0X01		/* KEY0 按键值 */
#define INVAKEY				0XFF		/* 无效的按键值 */
#define KEY_NUM				1			/* 按键数量 */

/* 中断 IO 描述结构体 */
struct irq_keydesc {
	int gpio;								/* gpio 编号 */
	int irqnum;								/* 中断号 */
	unsigned char value;					/* 按键对应的输入键值（如 KEY_0） */
	char name[10];							/* 按键名字 */
	irqreturn_t (*handler)(int, void *);	/* 中断服务函数 */
};

/* keyinput设备结构体 */
struct keyinput_dev{
	dev_t devid;			/* 设备号 */
	struct cdev cdev;		/* cdev结构 */
	struct class *class;	/* 类 */
	struct device *device;	/* 设备 */
	struct device_node	*nd; /* 设备树节点 */
	struct timer_list timer;/* 消抖定时器 */
	struct irq_keydesc irqkeydesc[KEY_NUM];	/* 按键描述数组 */
	unsigned char curkeynum;				/* 当前操作的按键号 */
	struct input_dev *inputdev;		/* 🔑 指向输入子系统设备结构体 */
};

struct keyinput_dev keyinputdev;	/* key input 设备全局实例 */

/* ===================== 按键中断处理函数 =====================
 *
 * 开启定时器延时 10ms，用于硬件消抖。
 */
static irqreturn_t key0_handler(int irq, void *dev_id)
{
	struct keyinput_dev *dev = (struct keyinput_dev *)dev_id;

	dev->curkeynum = 0;
	dev->timer.data = (volatile long)dev_id;
	mod_timer(&dev->timer, jiffies + msecs_to_jiffies(10));	/* 10ms 消抖定时 */
	return IRQ_RETVAL(IRQ_HANDLED);
}

/* ===================== 定时器超时服务函数 =====================
 *
 * 🔑 在此进行按键消抖确认，并使用 input 子系统 API 上报按键事件。
 */
void timer_function(unsigned long arg)
{
	unsigned char value;
	unsigned char num;
	struct irq_keydesc *keydesc;
	struct keyinput_dev *dev = (struct keyinput_dev *)arg;

	num = dev->curkeynum;
	keydesc = &dev->irqkeydesc[num];
	value = gpio_get_value(keydesc->gpio); 	/* 读取按键引脚电平 */
	
	if(value == 0){ 						/* 低电平：按键被按下 */
		/* 🔑 上报按键按下事件：
		 *   input_report_key(struct input_dev *dev, unsigned int code, int value)
		 *   - code  : 键值类型（这里是 KEY_0 = 11）
		 *   - value : 1 表示按下，0 表示松开
		 */
		input_report_key(dev->inputdev, keydesc->value, 1);
		
		/* 🔑 发送同步事件告知内核一包输入数据已就绪 */
		input_sync(dev->inputdev);
	} else { 									/* 高电平：按键被松开 */
		/* 🔑 上报按键释放事件 */
		input_report_key(dev->inputdev, keydesc->value, 0);
		input_sync(dev->inputdev);
	}	
}

/* ===================== 按键初始化及输入子系统配置 ===================== */
static int keyio_init(void)
{
	unsigned char i = 0;
	char name[10];
	int ret = 0;
	
	/* 1、在设备树中查找 "/key" 节点 */
	keyinputdev.nd = of_find_node_by_path("/key");
	if (keyinputdev.nd== NULL){
		printk("key node not found!\r\n");
		return -EINVAL;
	} 

	/* 2、从设备树中提取 GPIO 引脚信息 */
	for (i = 0; i < KEY_NUM; i++) {
		keyinputdev.irqkeydesc[i].gpio = of_get_named_gpio(keyinputdev.nd ,"key-gpio", i);
		if (keyinputdev.irqkeydesc[i].gpio < 0) {
			printk("can't get key%d gpio\r\n", i);
		}
	}
	
	/* 3、申请 GPIO 并初始化引脚为输入模式，解析中断号 */
	for (i = 0; i < KEY_NUM; i++) {
		memset(keyinputdev.irqkeydesc[i].name, 0, sizeof(name));	
		sprintf(keyinputdev.irqkeydesc[i].name, "KEY%d", i);		
		gpio_request(keyinputdev.irqkeydesc[i].gpio, name);
		gpio_direction_input(keyinputdev.irqkeydesc[i].gpio);	
		keyinputdev.irqkeydesc[i].irqnum = irq_of_parse_and_map(keyinputdev.nd, i); /* 解析中断号 */
	}
	
	/* 4、设置中断回调，并绑定 Linux 标准键值 KEY_0 */
	keyinputdev.irqkeydesc[0].handler = key0_handler;
	keyinputdev.irqkeydesc[0].value = KEY_0; /* 🔑 绑定 Linux 标准键值：数字键 0 (对应键值 11) */
	
	/* 5、申请中断 */
	for (i = 0; i < KEY_NUM; i++) {
		ret = request_irq(keyinputdev.irqkeydesc[i].irqnum, keyinputdev.irqkeydesc[i].handler, 
		                 IRQF_TRIGGER_FALLING|IRQF_TRIGGER_RISING, keyinputdev.irqkeydesc[i].name, &keyinputdev);
		if(ret < 0){
			printk("irq %d request failed!\r\n", keyinputdev.irqkeydesc[i].irqnum);
			return -EFAULT;
		}
	}

	/* 6、初始化消抖定时器 */
	init_timer(&keyinputdev.timer);
	keyinputdev.timer.function = timer_function;

	/* 7、🔑 核心步骤：申请并分配 input_dev 结构体 */
	keyinputdev.inputdev = input_allocate_device();
	if (!keyinputdev.inputdev) {
		printk("allocate input device failed!\r\n");
		return -ENOMEM;
	}
	keyinputdev.inputdev->name = KEYINPUT_NAME;

	/* 8、🔑 核心步骤：设置输入设备能产生哪些事件、按键码
	 *
	 * 常用方式有二：
	 * 方式 A（已被下面方式B替代，仅作注释讲解）：
	 *   __set_bit(EV_KEY, keyinputdev.inputdev->evbit);  // 产生按键事件
	 *   __set_bit(EV_REP, keyinputdev.inputdev->evbit);  // 产生长按连发事件
	 *   __set_bit(KEY_0,  keyinputdev.inputdev->keybit); // 能够产生的按键是 KEY_0
	 *
	 * 方式 B（更安全规范）：
	 *   使用内核函数 `input_set_capability` 声明设备的事件源和具体功能：
	 *   - `evbit[0]` 赋值设置可产生 EV_KEY 和 EV_REP 两种事件类型。
	 *   - `input_set_capability` 进一步指定当发生 EV_KEY 事件时，上报的键码是 KEY_0。
	 */
	keyinputdev.inputdev->evbit[0] = BIT_MASK(EV_KEY) | BIT_MASK(EV_REP);
	input_set_capability(keyinputdev.inputdev, EV_KEY, KEY_0);

	/* 9、🔑 核心步骤：注册输入设备到内核中
	 *
	 * 成功注册后，系统将自动接管该输入设备的所有文件操作接口，
	 * 并在 /dev/input/ 下生成对应的 event 节点文件（应用层可直接 read 获取输入事件）。
	 */
	ret = input_register_device(keyinputdev.inputdev);
	if (ret) {
		printk("register input device failed!\r\n");
		input_free_device(keyinputdev.inputdev);
		return ret;
	}
	return 0;
}

/* ===================== 驱动加载入口 ===================== */
static int __init keyinput_init(void)
{
	return keyio_init();
}

/* ===================== 驱动注销出口 ===================== */
static void __exit keyinput_exit(void)
{
	unsigned int i = 0;
	
	/* 1、删除定时器 */
	del_timer_sync(&keyinputdev.timer);
		
	/* 2、释放中断和引脚 */
	for (i = 0; i < KEY_NUM; i++) {
		free_irq(keyinputdev.irqkeydesc[i].irqnum, &keyinputdev);
		gpio_free(keyinputdev.irqkeydesc[i].gpio);
	}
	
	/* 3、🔑 注销并释放输入设备 */
	input_unregister_device(keyinputdev.inputdev);
	input_free_device(keyinputdev.inputdev);
	
	printk("keyinput driver removed!\r\n");
}

module_init(keyinput_init);
module_exit(keyinput_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("zuozhongkai");
