/*
 * ============================================================================
 * 【16_asyncnoti —— 异步通知驱动实验】
 * ============================================================================
 *
 * 一、实验目的
 * ──────────
 *   前三个实验演示了三种 IO 访问方式，但都有一个共同特点：
 *   应用层要么在 read() 中阻塞，要么主动调用 poll/select 去"问"驱动有没有数据。
 *   本质上都是 **应用层主动去查询** 驱动的状态。
 *
 *   本实验引入第四种方式：**异步通知（Asynchronous Notification）**
 *   · 驱动在有数据时 **主动** 向应用层发送信号（SIGIO）
 *   · 应用层注册一个信号处理函数，收到信号后再去 read() 数据
 *   · 应用层的主循环可以做任何事情（甚至 sleep），完全不需要轮询！
 *
 *   这类似于"快递到了主动打电话通知你"，而不是你每隔 5 分钟去查快递柜。
 *
 * 二、四种 IO 方式完整对比
 * ────────────────────────
 *
 *   ┌────────────┬───────────────┬────────────────────────┬──────────────┐
 *   │    方式     │ 谁主动？       │ 驱动端实现              │ 应用端实现    │
 *   ├────────────┼───────────────┼────────────────────────┼──────────────┤
 *   │ 阻塞 IO    │ 应用层主动 read│ wait_event/schedule    │ read() 阻塞  │
 *   │ 非阻塞+多路 │ 应用层主动问  │ .poll + poll_wait      │ select/poll  │
 *   │ 异步通知   │ 🔑 驱动主动推 │ .fasync + kill_fasync  │ signal+fcntl │
 *   │ 忙轮询     │ 应用层主动轮询│ 无                     │ while+read   │
 *   └────────────┴───────────────┴────────────────────────┴──────────────┘
 *
 * 三、核心知识点：Linux 异步通知机制
 * ──────────────────────────────────
 *
 *   异步通知的本质是：驱动通过 Linux 信号机制（signal）向应用进程发送 SIGIO 信号。
 *
 *   涉及的关键 API：
 *
 *   【驱动端】
 *   1) struct fasync_struct *async_queue  —— 异步通知队列（设备结构体成员）
 *   2) fasync_helper(fd, filp, on, &async_queue)
 *      → 帮助函数，用于初始化/释放 fasync_struct
 *      → 在 .fasync 回调中调用
 *   3) kill_fasync(&async_queue, SIGIO, POLL_IN)
 *      → 向注册了异步通知的进程发送 SIGIO 信号
 *      → POLL_IN 表示数据可读
 *
 *   【应用端】（需要三步设置！）
 *   1) signal(SIGIO, handler)          —— 注册 SIGIO 信号处理函数
 *   2) fcntl(fd, F_SETOWN, getpid())   —— 告诉驱动"信号发给我这个进程"
 *   3) fcntl(fd, F_SETFL, flags|FASYNC)—— 开启异步通知（触发驱动的 .fasync）
 *
 * 四、完整信号传递流程
 * ──────────────────────
 *
 *   ┌──────────────────────────────────────────────────────────────────┐
 *   │ 【初始化阶段】应用层设置异步通知                                 │
 *   │                                                                  │
 *   │  App:  signal(SIGIO, sigio_handler)    ← 注册信号处理函数        │
 *   │  App:  fcntl(fd, F_SETOWN, getpid())   ← 设置接收进程 PID       │
 *   │  App:  fcntl(fd, F_SETFL, flags|FASYNC) ← 开启异步通知          │
 *   │           │                                                      │
 *   │           ▼ 内核调用驱动的 .fasync 回调                          │
 *   │  Driver: fasync_helper(fd, filp, on, &async_queue)              │
 *   │           → 将当前进程注册到 async_queue 链表中                  │
 *   └──────────────────────────────────────────────────────────────────┘
 *
 *   ┌──────────────────────────────────────────────────────────────────┐
 *   │ 【运行阶段】按键事件触发信号                                     │
 *   │                                                                  │
 *   │  Hardware: 按键按下/释放 → 硬件中断                              │
 *   │           ↓                                                      │
 *   │  ISR:    key0_handler() → mod_timer(10ms)                       │
 *   │           ↓                                                      │
 *   │  Timer:  timer_function()                                       │
 *   │           → 确认按键状态，设置 keyvalue/releasekey               │
 *   │           → kill_fasync(&async_queue, SIGIO, POLL_IN) 🔑        │
 *   │           ↓ 内核向 App 进程发送 SIGIO 信号                       │
 *   │  App:    sigio_handler() 被自动调用                              │
 *   │           → read(fd, &data, sizeof(data))                       │
 *   │           → 打印按键值                                           │
 *   └──────────────────────────────────────────────────────────────────┘
 *
 *   ┌──────────────────────────────────────────────────────────────────┐
 *   │ 【关闭阶段】应用层 close()                                       │
 *   │                                                                  │
 *   │  App:    close(fd)                                              │
 *   │           ↓ 内核调用驱动的 .release 回调                         │
 *   │  Driver: imx6uirq_fasync(-1, filp, 0)                          │
 *   │           → fasync_helper(-1, filp, 0, &async_queue)            │
 *   │           → 从 async_queue 中移除当前进程                        │
 *   └──────────────────────────────────────────────────────────────────┘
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
#include <linux/semaphore.h>
#include <linux/timer.h>
#include <linux/of_irq.h>
#include <linux/irq.h>
#include <linux/fcntl.h>	/* 🔑 O_FASYNC / FASYNC 标志定义 */
#include <linux/wait.h>
#include <linux/poll.h>
#include <asm/mach/map.h>
#include <asm/uaccess.h>
#include <asm/io.h>
/***************************************************************
Copyright © ALIENTEK Co., Ltd. 1998-2029. All rights reserved.
文件名		: asyncnoti.c
作者	  	: 左忠凯
版本	   	: V1.0
描述	   	: 非阻塞IO访问
其他	   	: 无
论坛 	   	: www.openedv.com
日志	   	: 初版V1.0 2019/8/13 左忠凯创建
***************************************************************/
#define IMX6UIRQ_CNT		1			/* 设备号个数 	*/
#define IMX6UIRQ_NAME		"asyncnoti"	/* 名字 		*/
#define KEY0VALUE			0X01		/* KEY0按键值 	*/
#define INVAKEY				0XFF		/* 无效的按键值 */
#define KEY_NUM				1			/* 按键数量 	*/

/* ===================== 中断IO描述结构体 ===================== */
struct irq_keydesc {
	int gpio;								/* 按键使用的 GPIO 编号 */
	int irqnum;								/* 该 GPIO 对应的中断号 */
	unsigned char value;					/* 按键对应的键值 */
	char name[10];							/* 中断名称 */
	irqreturn_t (*handler)(int, void *);	/* 中断服务函数指针 */
};

/* ===================== 设备结构体 =====================
 * 🔑 相比 15_noblockio，新增了一个关键成员：
 *    struct fasync_struct *async_queue —— 异步通知队列
 *
 * fasync_struct 是内核中用于管理异步通知的数据结构，
 * 它记录了哪些进程需要接收 SIGIO 信号。
 * 内核自动管理这个链表，驱动只需：
 *   · 在 .fasync 回调中调用 fasync_helper() 来添加/删除
 *   · 在有数据时调用 kill_fasync() 来发送信号
 */
struct imx6uirq_dev{
	dev_t devid;			/* 设备号 	 */	
	struct cdev cdev;		/* cdev 	*/                 
	struct class *class;	/* 类 		*/
	struct device *device;	/* 设备 	 */
	int major;				/* 主设备号	  */
	int minor;				/* 次设备号   */
	struct device_node	*nd; /* 设备节点 */	
	atomic_t keyvalue;		/* 有效的按键键值 */
	atomic_t releasekey;	/* 标记是否完成一次完成的按键，包括按下和释放 */
	struct timer_list timer;/* 定义一个定时器*/
	struct irq_keydesc irqkeydesc[KEY_NUM];	/* 按键描述数组 */
	unsigned char curkeynum;				/* 当前按键号 */
	wait_queue_head_t r_wait;				/* 读等待队列头（保留，支持阻塞/poll） */

	/* 🔑🔑🔑 本实验新增：异步通知队列 🔑🔑🔑
	 *
	 * struct fasync_struct 内部包含：
	 *   - fa_file  ：关联的 struct file 指针
	 *   - fa_fd    ：文件描述符
	 *   - fa_next  ：链表指针（支持多个进程注册异步通知）
	 *   - ...
	 *
	 * 初始值为 NULL，表示还没有进程注册异步通知
	 */
	struct fasync_struct *async_queue;		/* 异步相关结构体 */
};

struct imx6uirq_dev imx6uirq;	/* 全局设备实例 */

/* ===================== 中断服务函数 =====================
 * 与前几个实验相同：按键中断 → 启动 10ms 定时器消抖
 */
static irqreturn_t key0_handler(int irq, void *dev_id)
{
	struct imx6uirq_dev *dev = (struct imx6uirq_dev*)dev_id;

	dev->curkeynum = 0;
	dev->timer.data = (volatile long)dev_id;
	mod_timer(&dev->timer, jiffies + msecs_to_jiffies(10));	/* 10ms定时 */
	return IRQ_RETVAL(IRQ_HANDLED);
}

/* ===================== 定时器回调函数 =====================
 *
 * 🔑🔑🔑 本实验的核心改动在这里：
 * 不再用 wake_up_interruptible() 唤醒等待队列，
 * 而是用 kill_fasync() 向应用进程发送 SIGIO 信号！
 *
 * 执行上下文：软中断上下文（不可休眠）
 */
void timer_function(unsigned long arg)
{
	unsigned char value;
	unsigned char num;
	struct irq_keydesc *keydesc;
	struct imx6uirq_dev *dev = (struct imx6uirq_dev *)arg;

	num = dev->curkeynum;
	keydesc = &dev->irqkeydesc[num];

	value = gpio_get_value(keydesc->gpio); 	/* 读取IO值 */
	if(value == 0){ 						/* 按下按键 */
		atomic_set(&dev->keyvalue, keydesc->value);
	}
	else{ 									/* 按键松开 */
		atomic_set(&dev->keyvalue, 0x80 | keydesc->value);
		atomic_set(&dev->releasekey, 1);	/* 标记松开按键 */
	}               

	/* ===== 🔑🔑🔑 发送异步通知信号 🔑🔑🔑 =====
	 *
	 * kill_fasync(&async_queue, sig, band) 参数说明：
	 *   &async_queue ：异步通知队列指针（指向我们设备结构体中的成员）
	 *   SIGIO        ：要发送的信号编号（异步 IO 通知统一使用 SIGIO）
	 *   POLL_IN      ：可读事件（对应 select 中的"可读"）
	 *
	 * 调用后，内核会遍历 async_queue 中注册的所有进程，
	 * 向每个进程发送 SIGIO 信号。进程收到信号后，
	 * 其之前通过 signal() 注册的信号处理函数会被自动调用。
	 *
	 * ⚠️ 必须先检查 dev->async_queue 是否为 NULL！
	 * 如果没有任何进程注册异步通知（即应用层没有执行 fcntl FASYNC），
	 * async_queue 为 NULL，此时调用 kill_fasync 会出问题。
	 */
	if(atomic_read(&dev->releasekey)) {		/* 一次完整的按键过程 */
		if(dev->async_queue)
			kill_fasync(&dev->async_queue, SIGIO, POLL_IN);	/* 释放SIGIO信号 */
	}

#if 0
	/* 之前实验的做法：唤醒等待队列中的进程
	 * 本实验改为发送信号，所以注释掉了
	 */
	/* 唤醒进程 */
	if(atomic_read(&dev->releasekey)) {	/* 完成一次按键过程 */
		/* wake_up(&dev->r_wait); */
		wake_up_interruptible(&dev->r_wait);
	}
#endif
}

/* ===================== 按键 IO 初始化 =====================
 * 与前几个实验相同
 */
static int keyio_init(void)
{
	unsigned char i = 0;
	char name[10];
	int ret = 0;
	
	imx6uirq.nd = of_find_node_by_path("/key");
	if (imx6uirq.nd== NULL){
		printk("key node not find!\r\n");
		return -EINVAL;
	} 

	/* 提取GPIO */
	for (i = 0; i < KEY_NUM; i++) {
		imx6uirq.irqkeydesc[i].gpio = of_get_named_gpio(imx6uirq.nd ,"key-gpio", i);
		if (imx6uirq.irqkeydesc[i].gpio < 0) {
			printk("can't get key%d\r\n", i);
		}
	}
	
	/* 初始化key所使用的IO，并且设置成中断模式 */
	for (i = 0; i < KEY_NUM; i++) {
		memset(imx6uirq.irqkeydesc[i].name, 0, sizeof(name));	/* 缓冲区清零 */
		sprintf(imx6uirq.irqkeydesc[i].name, "KEY%d", i);		/* 组合名字 */
		gpio_request(imx6uirq.irqkeydesc[i].gpio, name);
		gpio_direction_input(imx6uirq.irqkeydesc[i].gpio);	
		imx6uirq.irqkeydesc[i].irqnum = irq_of_parse_and_map(imx6uirq.nd, i);
#if 0
		imx6uirq.irqkeydesc[i].irqnum = gpio_to_irq(imx6uirq.irqkeydesc[i].gpio);
#endif
	}

	/* 申请中断 */
	imx6uirq.irqkeydesc[0].handler = key0_handler;
	imx6uirq.irqkeydesc[0].value = KEY0VALUE;
	
	for (i = 0; i < KEY_NUM; i++) {
		ret = request_irq(imx6uirq.irqkeydesc[i].irqnum, imx6uirq.irqkeydesc[i].handler, 
		                 IRQF_TRIGGER_FALLING|IRQF_TRIGGER_RISING, imx6uirq.irqkeydesc[i].name, &imx6uirq);
		if(ret < 0){
			printk("irq %d request failed!\r\n", imx6uirq.irqkeydesc[i].irqnum);
			return -EFAULT;
		}
	}

	/* 创建定时器 */
    init_timer(&imx6uirq.timer);
    imx6uirq.timer.function = timer_function;

	/* 初始化等待队列头（保留，为了兼容阻塞/poll 模式） */
	init_waitqueue_head(&imx6uirq.r_wait);
	return 0;
}

/* ===================== open 函数 ===================== */
static int imx6uirq_open(struct inode *inode, struct file *filp)
{
	filp->private_data = &imx6uirq;	/* 设置私有数据 */
	return 0;
}

/* ===================== read 函数 =====================
 * 与 15_noblockio 相同，同时支持阻塞和非阻塞模式。
 * 在异步通知场景下，应用层在信号处理函数中调用此 read()，
 * 此时 releasekey 已经被设置为 1，所以能立即读到数据。
 */
static ssize_t imx6uirq_read(struct file *filp, char __user *buf, size_t cnt, loff_t *offt)
{
	int ret = 0;
	unsigned char keyvalue = 0;
	unsigned char releasekey = 0;
	struct imx6uirq_dev *dev = (struct imx6uirq_dev *)filp->private_data;

	if (filp->f_flags & O_NONBLOCK)	{ /* 非阻塞访问 */
		if(atomic_read(&dev->releasekey) == 0)	/* 没有按键按下，返回-EAGAIN */
			return -EAGAIN;
	} else {							/* 阻塞访问 */
		/* 加入等待队列，等待被唤醒,也就是有按键按下 */
 		ret = wait_event_interruptible(dev->r_wait, atomic_read(&dev->releasekey)); 
		if (ret) {
			goto wait_error;
		}
	}

	keyvalue = atomic_read(&dev->keyvalue);
	releasekey = atomic_read(&dev->releasekey);

	if (releasekey) { /* 有按键按下 */	
		if (keyvalue & 0x80) {
			keyvalue &= ~0x80;
			ret = copy_to_user(buf, &keyvalue, sizeof(keyvalue));
		} else {
			goto data_error;
		}
		atomic_set(&dev->releasekey, 0);/* 按下标志清零 */
	} else {
		goto data_error;
	}
	return 0;

wait_error:
	return ret;
data_error:
	return -EINVAL;
}

/* ===================== poll 函数 =====================
 * 与 15_noblockio 相同，保留 poll/select 支持
 */
unsigned int imx6uirq_poll(struct file *filp, struct poll_table_struct *wait)
{
	unsigned int mask = 0;
	struct imx6uirq_dev *dev = (struct imx6uirq_dev *)filp->private_data;

	poll_wait(filp, &dev->r_wait, wait);	/* 将等待队列头添加到poll_table中 */
	
	if(atomic_read(&dev->releasekey)) {		/* 按键按下 */
		mask = POLLIN | POLLRDNORM;			/* 返回POLLIN */
	}
	return mask;
}

/* ===================== fasync 函数 =====================
 *
 * 🔑🔑🔑 本实验新增的核心回调函数
 *
 * 当应用层执行 fcntl(fd, F_SETFL, flags | FASYNC) 时，
 * 内核会调用驱动的 .fasync 回调函数。
 *
 * 驱动在此回调中只需要调用 fasync_helper() 即可。
 *
 * fasync_helper(fd, filp, on, &async_queue) 参数说明：
 *   fd          ：文件描述符
 *   filp        ：文件指针
 *   on          ：开启/关闭标志
 *                 · on != 0 → 将当前进程添加到 async_queue 链表
 *                 · on == 0 → 将当前进程从 async_queue 链表中移除
 *   &async_queue：指向设备结构体中的 fasync_struct 指针
 *
 * 返回值：成功返回正值或 0，失败返回负值
 */
static int imx6uirq_fasync(int fd, struct file *filp, int on)
{
	struct imx6uirq_dev *dev = (struct imx6uirq_dev *)filp->private_data;
	return fasync_helper(fd, filp, on, &dev->async_queue);
}

/* ===================== release 函数 =====================
 *
 * 🔑 应用层调用 close(fd) 时，驱动的 .release 会被调用。
 *
 * 此处必须将进程从 async_queue 中移除！
 * 调用 imx6uirq_fasync(-1, filp, 0)：
 *   · fd = -1  ：表示关闭
 *   · on = 0   ：表示移除（取消异步通知注册）
 *
 * 如果不这样做，进程退出后 async_queue 中仍然保留着已失效的进程信息，
 * 下次 kill_fasync() 时会试图向一个已经不存在的进程发送信号 → 内核异常！
 *
 * ⚠️ 这是 fasync 驱动中容易忽略的关键步骤！
 */
static int imx6uirq_release(struct inode *inode, struct file *filp)
{
	return imx6uirq_fasync(-1, filp, 0);
}

/* ===================== 设备操作函数集 =====================
 * 🔑 相比 15_noblockio，新增了两个成员：
 *   .fasync  → 支持异步通知的注册/注销
 *   .release → close 时清理 async_queue
 */
static struct file_operations imx6uirq_fops = {
	.owner = THIS_MODULE,
	.open = imx6uirq_open,
	.read = imx6uirq_read,
	.poll = imx6uirq_poll,
	.fasync = imx6uirq_fasync,		/* 🔑 新增：异步通知支持 */
	.release = imx6uirq_release,	/* 🔑 新增：关闭时清理 */
};

/* ===================== 驱动入口函数 ===================== */
static int __init imx6uirq_init(void)
{
	/* 1、构建设备号 */
	if (imx6uirq.major) {
		imx6uirq.devid = MKDEV(imx6uirq.major, 0);
		register_chrdev_region(imx6uirq.devid, IMX6UIRQ_CNT, IMX6UIRQ_NAME);
	} else {
		alloc_chrdev_region(&imx6uirq.devid, 0, IMX6UIRQ_CNT, IMX6UIRQ_NAME);
		imx6uirq.major = MAJOR(imx6uirq.devid);
		imx6uirq.minor = MINOR(imx6uirq.devid);
	}

	/* 2、注册字符设备 */
	cdev_init(&imx6uirq.cdev, &imx6uirq_fops);
	cdev_add(&imx6uirq.cdev, imx6uirq.devid, IMX6UIRQ_CNT);

	/* 3、创建类 */
	imx6uirq.class = class_create(THIS_MODULE, IMX6UIRQ_NAME);
	if (IS_ERR(imx6uirq.class)) {	
		return PTR_ERR(imx6uirq.class);
	}

	/* 4、创建设备 */
	imx6uirq.device = device_create(imx6uirq.class, NULL, imx6uirq.devid, NULL, IMX6UIRQ_NAME);
	if (IS_ERR(imx6uirq.device)) {
		return PTR_ERR(imx6uirq.device);
	}
		
	/* 5、初始化按键 */
	atomic_set(&imx6uirq.keyvalue, INVAKEY);
	atomic_set(&imx6uirq.releasekey, 0);
	keyio_init();
	return 0;
}

/* ===================== 驱动出口函数 ===================== */
static void __exit imx6uirq_exit(void)
{
	unsigned i = 0;
	/* 删除定时器 */
	del_timer_sync(&imx6uirq.timer);	/* 删除定时器 */
		
	/* 释放中断 */	
	for (i = 0; i < KEY_NUM; i++) {
		free_irq(imx6uirq.irqkeydesc[i].irqnum, &imx6uirq);
		gpio_free(imx6uirq.irqkeydesc[i].gpio);
	}
	cdev_del(&imx6uirq.cdev);
	unregister_chrdev_region(imx6uirq.devid, IMX6UIRQ_CNT);
	device_destroy(imx6uirq.class, imx6uirq.devid);
	class_destroy(imx6uirq.class);
}	
	
module_init(imx6uirq_init);
module_exit(imx6uirq_exit);
MODULE_LICENSE("GPL");