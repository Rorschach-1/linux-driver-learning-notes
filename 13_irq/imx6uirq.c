/*
 * ╔═══════════════════════════════════════════════════════════════════════════╗
 * ║            Linux 中断（Interrupt）驱动与定时器按键消抖例程                 ║
 * ║                                                                         ║
 * ║  本文件是 Linux 驱动异步事件处理的 **核心首个例程**（整体第十三个例程）。   ║
 * ║  主要讲解如何向内核注册一个硬件中断处理函数，并配合内核定时器实现高效、  ║
 * ║  非阻塞的按键机械消抖检测。                                             ║
 * ╚═══════════════════════════════════════════════════════════════════════════╝
 *
 * ┌──────────────────────────────────────────────────────────────────────┐
 * │           Linux 内核中断注册与映射机制（request_irq）                    │
 * ├──────────────────────────────────────────────────────────────────────┤
 * │                                                                    │
 * │  【什么是中断？】                                                  │
 * │    中断是处理器处理外部异步事件的基石。当按键按下时，GPIO 电平发生变化，│
 * │    中断控制器（GIC）通知 CPU。CPU 暂停当前程序，跳转执行中断服务函数。  │
 * │                                                                    │
 * │  【如何获取中断号？】                                               │
 * │    在设备树中，按键节点的 `interrupts` 属性描述了中断源。               │
 * │    驱动中获取中断号有两种常见方法：                                    │
 * │    - 方式一：`irq_of_parse_and_map(node, index)`【推荐，本例采用】       │
 * │      解析设备树节点中第 index 个中断信息，并映射为 Linux 系统中断号。   │
 * │    - 方式二：`gpio_to_irq(gpio_num)`                                    │
 * │      将 GPIO 编号直接翻译为对应的 GPIO 中断线中断号。                   │
 * │                                                                    │
 * │  【中断注册 API】                                                  │
 * │    `request_irq(irqnum, handler, flags, name, dev_id)`               │
 * │    - irqnum : 系统中断号。                                             │
 * │    - handler: 中断服务函数（ISR），当发生中断时，内核自动调用该函数。   │
 * │    - flags  : 触发标志（如 `IRQF_TRIGGER_FALLING` 下降沿触发；        │
 * │               `IRQF_TRIGGER_RISING` 上升沿触发，可以组合使用）。        │
 * │    - name   : 中断名称，可在开发板终端 `/proc/interrupts` 中查看到。    │
 * │    - dev_id : 共享/私有上下文指针（通常传入驱动主设备结构体指针）。     │
 * │               这极度重要：其不仅作为传给 ISR 的入参，也是注销中断时的 Key。│
 * │                                                                    │
 * │  【中断释放 API】                                                  │
 * │    `free_irq(irqnum, dev_id)`：释放中断。必须与 `request_irq` 配对。   │
 * │                                                                    │
 * └──────────────────────────────────────────────────────────────────────┘
 *
 * ┌──────────────────────────────────────────────────────────────────────┐
 * │           按键机械消抖原理：中断 + 定时器异步延时模式                    │
 * ├──────────────────────────────────────────────────────────────────────┤
 * │                                                                    │
 * │  【抖动危害与消抖思想】                                              │
 * │    按键在按下或松开瞬间，由于金属弹片的接触弹性，会产生 5-10ms 的高低电平 │
 * │    抖动。如果直接在中断里读取电平，会造成单次按键被识别为多次触发。      │
 * │                                                                    │
 * │  【消抖方案：定时器延时过滤】                                        │
 * │    1. 中断触发：按键按下或松开触发引脚沿变中断。                        │
 * │    2. ISR 执行（`key0_handler`）：在硬件中断服务函数中，**绝不读取电平**，│
 * │       而是直接调用 `mod_timer(&timer, jiffies + msecs_to_jiffies(10))`  │
 * │       将定时器往后设定 10ms。                                         │
 * │    3. 抖动期间：每一次电平抖动都会再次触发中断，ISR 再次执行 `mod_timer`│
 * │       使定时器到期时间重新向后顺延 10ms。                              │
 * │    4. 稳定期：抖动停止 10ms 后，定时器到期，执行定时器回调（中断上下文）。│
 * │       此时调用 `gpio_get_value` 读取 IO 电平，这时的电平必定是稳定的。  │
 * │                                                                    │
 * └──────────────────────────────────────────────────────────────────────┘
 */

/* =========================================================================
 *  【准备工作 A】头文件包含
 * =========================================================================
 */
#include <linux/types.h>    /* 内核类型 */
#include <linux/kernel.h>   /* 内核服务 */
#include <linux/delay.h>    /* 延时 */
#include <linux/ide.h>      /* 杂项 */
#include <linux/init.h>     /* __init 与 __exit */
#include <linux/module.h>   /* 模块授权等 */
#include <linux/errno.h>    /* 错误码 */
#include <linux/gpio.h>     /* GPIO 子系统 */
#include <linux/cdev.h>     /* cdev 字符设备 */
#include <linux/device.h>   /* 自动建节点 */
#include <linux/of.h>       /* 设备树 API */
#include <linux/of_address.h>/* 设备树地址映射 */
#include <linux/of_gpio.h>  /* 设备树 GPIO */
#include <linux/semaphore.h>/* 信号量 */
#include <linux/timer.h>    /* 定时器 API */
#include <linux/of_irq.h>   /* 设备树中断获取 API (irq_of_parse_and_map) */
#include <linux/irq.h>      /* 中断触发标志 (IRQF_TRIGGER_*) */

#include <asm/mach/map.h>   /* 内存映射 */
#include <asm/uaccess.h>    /* 用户/内核空间内存拷贝 */
#include <asm/io.h>         /* I/O 读写 */

/***************************************************************
Copyright © ALIENTEK Co., Ltd. 1998-2029. All rights reserved.
文件名		: imx6uirq.c
作者	  	: 左忠凯
版本	   	: V1.0
描述	   	: Linux中断驱动实验
其他	   	: 无
论坛 	   	: www.openedv.com
日志	   	: 初版V1.0 2019/7/26 左忠凯创建
***************************************************************/

/* =========================================================================
 *  【准备工作 B】宏定义与常量
 * =========================================================================
 */
#define IMX6UIRQ_CNT		1			/* 设备号个数 */
#define IMX6UIRQ_NAME		"imx6uirq"	/* 设备节点名称 (/dev/imx6uirq) */
#define KEY0VALUE			0X01		/* KEY0 的有效键值 */
#define INVAKEY				0XFF		/* 无效的按键值 */
#define KEY_NUM				1			/* 驱动支持的按键个数 */

/* =========================================================================
 *  【辅助结构体】中断 I/O 描述符
 * =========================================================================
 */
struct irq_keydesc {
	int gpio;								/* 按键引脚的 GPIO 编号 */
	int irqnum;								/* 解析出的系统中断号 */
	unsigned char value;					/* 按键对应的特征键值 (如 0x01) */
	char name[10];							/* 按键中断的标识名称 */
	irqreturn_t (*handler)(int, void *);	/* 中断处理函数指针 (ISR) */
};

/* =========================================================================
 *  【主设备结构】imx6uirq 设备结构体
 * =========================================================================
 */
struct imx6uirq_dev{
	dev_t devid;			/* 设备号 */
	struct cdev cdev;		/* 字符设备结构 */
	struct class *class;	/* 设备类 */
	struct device *device;	/* 设备实例 */
	int major;				/* 主设备号 */
	int minor;				/* 次设备号 */
	struct device_node	*nd;/* 设备树中的按键节点 */
	atomic_t keyvalue;		/* 缓存的最新按键键值 (使用原子变量防止竞态) */
	atomic_t releasekey;	/* 按键释放标志：1代表完成一次“按下到松开”的完整动作 */
	struct timer_list timer;/* 用于消抖的软件定时器 */
	struct irq_keydesc irqkeydesc[KEY_NUM];	/* 中断按键描述数组 */
	unsigned char curkeynum;				/* 当前触发中断的按键序号 */
};

struct imx6uirq_dev imx6uirq;	/* 全局中断驱动设备结构体 */

/* =========================================================================
 *  【中断服务程序 (ISR)】按键硬件触发
 * =========================================================================
 */
/**
 * @description		: 按键硬中断服务函数
 * @param - irq 	: 触发中断的系统中断号
 * @param - dev_id	: 注册中断时绑定的共享设备上下文指针 (指向 imx6uirq)
 * @return 			: 中断执行处理结果
 */
static irqreturn_t key0_handler(int irq, void *dev_id)
{
	struct imx6uirq_dev *dev = (struct imx6uirq_dev *)dev_id;

	dev->curkeynum = 0;              /* 标记当前触发的按键序号为 0 (KEY0) */
	dev->timer.data = (volatile long)dev_id; /* 将设备指针挂载到定时器参数中 */
	
	/* 
	 * 【消抖核心：顺延定时器】
	 * 每次按键沿变（无论是按下还是抖动）触发此中断时，
	 * 直接调用 mod_timer 强制将消抖定时器顺延 10 毫秒。
	 * 从而跳过按键机械触点闭合/开启初期的剧烈抖动区间。
	 */
	mod_timer(&dev->timer, jiffies + msecs_to_jiffies(10));	/* 10ms定时消抖 */
	
	return IRQ_RETVAL(IRQ_HANDLED);  /* 返回中断处理已完成 */
}

/* =========================================================================
 *  【定时器回调函数】抖动静止后执行 (Softirq 软中断上下文)
 * =========================================================================
 */
/**
 * @description	: 定时器到期服务函数 (在没有抖动干扰 10ms 后触发)
 * @param - arg	: 注册定时器时传入的设备指针
 * @return 		: 无
 */
void timer_function(unsigned long arg)
{
	unsigned char value;
	unsigned char num;
	struct irq_keydesc *keydesc;
	struct imx6uirq_dev *dev = (struct imx6uirq_dev *)arg;

	num = dev->curkeynum;              /* 获取当前发生事件的按键序号 */
	keydesc = &dev->irqkeydesc[num];  /* 获取该按键的中断描述符 */

	/* 读取此时稳定的引脚电平 */
	value = gpio_get_value(keydesc->gpio); 	
	
	if(value == 0){ 						
		/* 
		 * 稳定电平为 0：代表按键被【按下】。
		 * 此时将原子键值 keyvalue 存为对应数值 (如 0x01)
		 */
		atomic_set(&dev->keyvalue, keydesc->value);
	}
	else{ 									
		/* 
		 * 稳定电平为 1：代表按键被【松开】。
		 * 1. 采用最高位或运算（0x80 | 键值）来作为松开事件的标识 (如 0x81)。
		 * 2. 标记 releasekey = 1，表示经历了一次完整的“按下-松开”周期，按键事件已就绪。
		 */
		atomic_set(&dev->keyvalue, 0x80 | keydesc->value);
		atomic_set(&dev->releasekey, 1);				
	}	
}

/* =========================================================================
 *  【硬件配置】获取并配置 GPIO 中断引脚
 * =========================================================================
 */
/**
 * @description	: 按键IO与中断的初始化配置
 * @param 		: 无
 * @return 		: 0 成功; 负值 失败
 */
static int keyio_init(void)
{
	unsigned char i = 0;
	int ret = 0;
	
	/* 1. 寻找设备树按键节点 "/key" */
	imx6uirq.nd = of_find_node_by_path("/key");
	if (imx6uirq.nd== NULL){
		printk("key node not find!\r\n");
		return -EINVAL;
	} 

	/* 2. 获取按键对应的 GPIO 引脚编号 */
	for (i = 0; i < KEY_NUM; i++) {
		imx6uirq.irqkeydesc[i].gpio = of_get_named_gpio(imx6uirq.nd ,"key-gpio", i);
		if (imx6uirq.irqkeydesc[i].gpio < 0) {
			printk("can't get key%d\r\n", i);
		}
	}
	
	/* 3. 配置引脚并获取对应的系统中断号 */
	for (i = 0; i < KEY_NUM; i++) {
		memset(imx6uirq.irqkeydesc[i].name, 0, sizeof(imx6uirq.irqkeydesc[i].name));
		sprintf(imx6uirq.irqkeydesc[i].name, "KEY%d", i); /* 名字组合，如 "KEY0" */
		
		/* 申请并配置为输入 */
		gpio_request(imx6uirq.irqkeydesc[i].gpio, imx6uirq.irqkeydesc[i].name);
		gpio_direction_input(imx6uirq.irqkeydesc[i].gpio);	
		
		/* 
		 * 【关键解析：设备树中断号映射】
		 * 解析设备树属性，自动将其映射生成对应的内核中断号。
		 */
		imx6uirq.irqkeydesc[i].irqnum = irq_of_parse_and_map(imx6uirq.nd, i);
#if 0
		/* 传统方式：直接将 GPIO 引脚编号转译为中断线中断号，设备树框架下不推荐 */
		imx6uirq.irqkeydesc[i].irqnum = gpio_to_irq(imx6uirq.irqkeydesc[i].gpio);
#endif
		printk("key%d:gpio=%d, irqnum=%d\r\n",i, imx6uirq.irqkeydesc[i].gpio, 
                                         imx6uirq.irqkeydesc[i].irqnum);
	}
	
	/* 4. 绑定按键描述符中的 ISR 回调和键值 */
	imx6uirq.irqkeydesc[0].handler = key0_handler;
	imx6uirq.irqkeydesc[0].value = KEY0VALUE;
	
	/* 5. 向内核注册/申请硬件中断 (request_irq) */
	for (i = 0; i < KEY_NUM; i++) {
		ret = request_irq(imx6uirq.irqkeydesc[i].irqnum, 
		                 imx6uirq.irqkeydesc[i].handler, 
		                 IRQF_TRIGGER_FALLING | IRQF_TRIGGER_RISING, /* 双边沿触发，检测按下与释放 */
		                 imx6uirq.irqkeydesc[i].name, 
		                 &imx6uirq); /* 传入主结构体作为 dev_id 传入回调参数 */
		if(ret < 0){
			printk("irq %d request failed!\r\n", imx6uirq.irqkeydesc[i].irqnum);
			return -EFAULT;
		}
	}

	/* 6. 初始化消抖软件定时器 (回调函数为 timer_function) */
	init_timer(&imx6uirq.timer);
	imx6uirq.timer.function = timer_function;
	return 0;
}

/* =========================================================================
 *  【字符设备操作函数】file_operations 成员实现
 * =========================================================================
 */

/**
 * @description		: 打开设备
 */
static int imx6uirq_open(struct inode *inode, struct file *filp)
{
	filp->private_data = &imx6uirq;	/* 绑定私有数据 */
	return 0;
}

/**
 * @description     : 从设备读取按键数据 (此时仍为非阻塞查询方式)
 * @param - filp    : 文件指针
 * @param - buf     : 用户层数据接收缓冲区指针
 * @param - cnt     : 缓冲区长度
 * @param - offt    : 偏移量
 * @return          : 拷贝字节数; 负数代表错误
 */
static ssize_t imx6uirq_read(struct file *filp, char __user *buf, size_t cnt, loff_t *offt)
{
	int ret = 0;
	unsigned char keyvalue = 0;
	unsigned char releasekey = 0;
	struct imx6uirq_dev *dev = (struct imx6uirq_dev *)filp->private_data;

	/* 原子性读取键值和按键释放标记 */
	keyvalue = atomic_read(&dev->keyvalue);
	releasekey = atomic_read(&dev->releasekey);

	/* 
	 * 【局限性提示：依然是轮询模式】
	 * 尽管底层硬件的检测已经升级为高效的中断异步响应，
	 * 但由于还未引入“等待队列”，本 read() 调用：
	 * - 如果有按键被释放（releasekey 为 1），则返回键值。
	 * - 如果此时没有按键动作（releasekey 为 0），则直接进入 data_error 返回错误码 `-EINVAL`。
	 * 这导致用户空间应用层只能在 while(1) 循环里以 100% CPU 负荷疯狂读取本驱动，
	 * 该问题将在下一章 `14_blockio`（阻塞IO）中引入等待队列进行完美解决。
	 */
	if (releasekey) { /* 检测到有一次按键释放 */	
		if (keyvalue & 0x80) { /* 验证高位是否包含释放标识 */
			keyvalue &= ~0x80; /* 清除高位释放标志，还原真实键值 (如 0x01) */
			ret = copy_to_user(buf, &keyvalue, sizeof(keyvalue));
		} else {
			goto data_error;
		}
		atomic_set(&dev->releasekey, 0); /* 处理完毕，清除释放事件标志 */
	} else {
		goto data_error;
	}
	return 0;
	
data_error:
	return -EINVAL; /* 无有效按键数据时，直接向用户空间返回错误码 */
}

/* 
 * 字符设备操作接口绑定
 */
static struct file_operations imx6uirq_fops = {
	.owner = THIS_MODULE,
	.open = imx6uirq_open,
	.read = imx6uirq_read, /* 仅提供 open 与 read 接口 */
};

/* =========================================================================
 *  【模块加载】驱动入口函数 __init
 * =========================================================================
 */
/**
 * @description	: 驱动入口函数
 * @param 		: 无
 * @return 		: 0 成功; 其他 失败
 */
static int __init imx6uirq_init(void)
{
	/* 1、构建/分配字符设备号 */
	if (imx6uirq.major) {
		imx6uirq.devid = MKDEV(imx6uirq.major, 0);
		register_chrdev_region(imx6uirq.devid, IMX6UIRQ_CNT, IMX6UIRQ_NAME);
	} else {
		alloc_chrdev_region(&imx6uirq.devid, 0, IMX6UIRQ_CNT, IMX6UIRQ_NAME);
		imx6uirq.major = MAJOR(imx6uirq.devid);
		imx6uirq.minor = MINOR(imx6uirq.devid);
	}

	/* 2、注册字符设备 cdev */
	cdev_init(&imx6uirq.cdev, &imx6uirq_fops);
	cdev_add(&imx6uirq.cdev, imx6uirq.devid, IMX6UIRQ_CNT);

	/* 3、自动创建类 (sysfs) */
	imx6uirq.class = class_create(THIS_MODULE, IMX6UIRQ_NAME);
	if (IS_ERR(imx6uirq.class)) {
		return PTR_ERR(imx6uirq.class);
	}

	/* 4、自动创建设备节点 (生成 `/dev/imx6uirq`) */
	imx6uirq.device = device_create(imx6uirq.class, NULL, imx6uirq.devid, NULL, IMX6UIRQ_NAME);
	if (IS_ERR(imx6uirq.device)) {
		return PTR_ERR(imx6uirq.device);
	}
	
	/* 5、初始化原子状态变量，并启动按键 IO 与中断注册 */
	atomic_set(&imx6uirq.keyvalue, INVAKEY);
	atomic_set(&imx6uirq.releasekey, 0);
	keyio_init();
	
	return 0;
}

/* =========================================================================
 *  【模块卸载】驱动出口函数 __exit
 * =========================================================================
 */
/**
 * @description	: 驱动出口函数，清理相关资源
 * @param 		: 无
 * @return 		: 无
 */
static void __exit imx6uirq_exit(void)
{
	unsigned int i = 0;
	
	/* 1、同步删除消抖软件定时器 */
	del_timer_sync(&imx6uirq.timer);	
		
	/* 2、反向注销中断与释放 GPIO 资源 */
	for (i = 0; i < KEY_NUM; i++) {
		/* 
		 * 必须显式释放中断资源。
		 * 第二个参数 dev_id 必须与 request_irq 时传入的指针完全一致，
		 * 这是内核确认释放目标共享中断的关键钥匙。
		 */
		free_irq(imx6uirq.irqkeydesc[i].irqnum, &imx6uirq);
		
		/* 释放独占的 GPIO 引脚 */
		gpio_free(imx6uirq.irqkeydesc[i].gpio);
	}
	
	/* 3、注销字符设备 */
	cdev_del(&imx6uirq.cdev);
	unregister_chrdev_region(imx6uirq.devid, IMX6UIRQ_CNT);
	
	/* 4、销毁设备实例及类 */
	device_destroy(imx6uirq.class, imx6uirq.devid);
	class_destroy(imx6uirq.class);
}

/*
 * 入口与出口向内核注册
 */
module_init(imx6uirq_init);
module_exit(imx6uirq_exit);

/* 
 * 模块信息
 */
MODULE_LICENSE("GPL");
MODULE_AUTHOR("zuozhongkai");
