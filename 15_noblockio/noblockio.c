/*
 * ============================================================================
 * 【15_noblockio —— 非阻塞 IO 驱动实验】
 * ============================================================================
 *
 * 一、实验目的
 * ──────────
 *   前两个实验分别演示了两种极端的 IO 方式：
 *   · 13_irq  ：非阻塞轮询（while+read 忙等，CPU 100%）
 *   · 14_blockio：阻塞 IO（read 休眠等待，CPU 0%，但进程被"卡住"）
 *
 *   本实验引入第三种方式：**非阻塞 IO + poll/select 多路复用**
 *   · 应用层以 O_NONBLOCK 标志打开设备
 *   · 如果没有数据，read() 立即返回 -EAGAIN（不会休眠）
 *   · 通过 poll() 或 select() 让内核帮我们"监视"设备：
 *     - 有数据时通知应用层去 read
 *     - 超时时也返回，应用层可以做其他事
 *
 *   这是一种介于阻塞和忙等之间的高效方案，也是 Linux 网络编程中常用的模型。
 *
 * 二、三种 IO 方式对比
 * ──────────────────────
 *
 *   ┌──────────────┬───────────────┬────────────────┬───────────────────┐
 *   │    方式       │ 无数据时行为   │ CPU 效率        │ 适用场景          │
 *   ├──────────────┼───────────────┼────────────────┼───────────────────┤
 *   │ 忙轮询       │ 立即返回错误   │ ❌ 极差（100%） │ 几乎不用          │
 *   │ (13_irq)     │ 继续循环       │                │                   │
 *   ├──────────────┼───────────────┼────────────────┼───────────────────┤
 *   │ 阻塞 IO      │ 进程休眠       │ ✅ 好（≈0%）   │ 单设备简单场景    │
 *   │ (14_blockio) │ 直到有数据     │                │                   │
 *   ├──────────────┼───────────────┼────────────────┼───────────────────┤
 *   │ 非阻塞+多路  │ select/poll   │ ✅ 好（≈0%）   │ 多设备并发监控    │
 *   │ 复用(本实验)  │ 定时检查       │ + 可设超时     │ 网络/嵌入式       │
 *   └──────────────┴───────────────┴────────────────┴───────────────────┘
 *
 * 三、核心知识点：驱动层的 poll 函数
 * ──────────────────────────────────
 *   当应用层调用 select() 或 poll() 时，内核最终会调用驱动的 .poll 函数。
 *   驱动的 .poll 函数需要做两件事：
 *
 *   1) 调用 poll_wait(filp, &wq_head, wait)
 *      → 将当前设备的等待队列注册到 poll_table 中
 *      → ⚠️ poll_wait 本身不会休眠！它只是"注册"
 *      → 真正的休眠发生在 VFS 层的 do_poll/do_select 中
 *
 *   2) 检查设备状态，返回合适的掩码（mask）：
 *      · POLLIN | POLLRDNORM  —— 可读（有数据可以 read）
 *      · POLLOUT | POLLWRNORM —— 可写（有空间可以 write）
 *      · 0                    —— 无事件
 *
 * 四、整体架构图（select 为例）
 * ────────────────────────────
 *
 *   ┌────────────────────────────────────────────────────────────────────┐
 *   │                           应用层                                  │
 *   │  fd = open("/dev/noblockio", O_RDWR | O_NONBLOCK)                │
 *   │                                                                    │
 *   │  while(1) {                                                       │
 *   │      FD_ZERO(&readfds); FD_SET(fd, &readfds);                    │
 *   │      ret = select(fd+1, &readfds, NULL, NULL, &timeout);          │
 *   │      ──── select 会调用驱动的 poll 函数 ────                      │
 *   │      if (ret > 0 && FD_ISSET(fd, &readfds))                      │
 *   │          read(fd, &data, 1);  ← 此时数据肯定可读                  │
 *   │  }                                                                │
 *   └──────────────────────┬─────────────────────────────────────────────┘
 *                          │
 *                          ▼
 *   ┌────────────────────────────────────────────────────────────────────┐
 *   │                     VFS / 内核 select 实现                         │
 *   │  1. 遍历 fd_set 中每个 fd，调用对应驱动的 .poll()                  │
 *   │  2. 如果所有 fd 都返回 mask=0（无事件），进程休眠                   │
 *   │  3. 休眠直到：某个等待队列被 wake_up / 超时                        │
 *   │  4. 被唤醒后再次遍历所有 fd 的 .poll()，收集 mask                  │
 *   │  5. 返回就绪的 fd 数量给应用层                                     │
 *   └──────────────────────┬─────────────────────────────────────────────┘
 *                          │
 *                          ▼
 *   ┌────────────────────────────────────────────────────────────────────┐
 *   │                   驱动层 .poll / .read                             │
 *   │  imx6uirq_poll():                                                 │
 *   │    · poll_wait(filp, &r_wait, wait)  注册等待队列                  │
 *   │    · 检查 releasekey → 返回 POLLIN 或 0                           │
 *   │                                                                    │
 *   │  imx6uirq_read():                                                 │
 *   │    · 检查 f_flags & O_NONBLOCK：                                   │
 *   │      - 是非阻塞 → 无数据则返回 -EAGAIN                            │
 *   │      - 是阻塞    → 用 wait_event_interruptible 休眠               │
 *   └────────────────────────────────────────────────────────────────────┘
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
#include <linux/wait.h>		/* 等待队列相关 API：wait_queue_head_t、wake_up 等 */
#include <linux/poll.h>		/* 🔑 本实验新增：poll_wait()、POLLIN 等宏定义 */
#include <asm/mach/map.h>
#include <asm/uaccess.h>
#include <asm/io.h>
/***************************************************************
Copyright © ALIENTEK Co., Ltd. 1998-2029. All rights reserved.
文件名		: noblock.c
作者	  	: 左忠凯
版本	   	: V1.0
描述	   	: 非阻塞IO访问
其他	   	: 无
论坛 	   	: www.openedv.com
日志	   	: 初版V1.0 2019/7/26 左忠凯创建
***************************************************************/
#define IMX6UIRQ_CNT		1			/* 设备号个数 	*/
#define IMX6UIRQ_NAME		"noblockio"	/* 名字 		*/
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
 * 与 14_blockio 完全相同，包含 wait_queue_head_t r_wait
 * 等待队列在本实验中有双重用途：
 *   1) 支持阻塞 read（与 14_blockio 一样）
 *   2) 注册到 poll_table 中供 select/poll 使用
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

	wait_queue_head_t r_wait;	/* 读等待队列头（阻塞 + poll 共用） */
};

struct imx6uirq_dev imx6uirq;	/* 全局设备实例 */

/* ===================== 中断服务函数 =====================
 * 与前几个实验相同：启动 10ms 定时器消抖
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
 * 与 14_blockio 相同：消抖确认后设置键值，然后唤醒等待队列。
 *
 * 🔑 唤醒操作在非阻塞模式下也至关重要！
 * 虽然应用层用 O_NONBLOCK 打开（read 不会休眠），但 select/poll
 * 的底层实现 **会** 让进程休眠在等待队列上。
 * wake_up_interruptible() 唤醒的正是在 select/poll 中休眠的进程。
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

	/* 唤醒进程 —— 无论是阻塞 read 中休眠的进程，还是 select/poll 中休眠的进程 */
	if(atomic_read(&dev->releasekey)) {	/* 完成一次按键过程 */
		/* wake_up(&dev->r_wait); */
		wake_up_interruptible(&dev->r_wait);
	}
}

/* ===================== 按键 IO 初始化 =====================
 * 与 14_blockio 完全相同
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

	/* 初始化等待队列头 */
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
 *
 * 🔑🔑🔑 本实验的第一个核心改动：同时支持阻塞和非阻塞两种模式
 *
 * 通过检查 filp->f_flags 中的 O_NONBLOCK 标志来区分：
 *
 *   ┌──────────────────────────────────────────────────────────────┐
 *   │ 应用层 open() 传入的 flags     │ 驱动 read() 的行为          │
 *   ├────────────────────────────────┼─────────────────────────────┤
 *   │ O_RDWR                        │ 阻塞：无数据时 wait_event   │
 *   │ O_RDWR | O_NONBLOCK           │ 非阻塞：无数据时返回-EAGAIN │
 *   └──────────────────────────────────────────────────────────────┘
 *
 *   这种设计让同一个驱动既能被阻塞模式的应用使用，
 *   也能被非阻塞模式（poll/select）的应用使用，非常灵活。
 */
static ssize_t imx6uirq_read(struct file *filp, char __user *buf, size_t cnt, loff_t *offt)
{
	int ret = 0;
	unsigned char keyvalue = 0;
	unsigned char releasekey = 0;
	struct imx6uirq_dev *dev = (struct imx6uirq_dev *)filp->private_data;

	if (filp->f_flags & O_NONBLOCK)	{ /* ===== 非阻塞访问 ===== */
		/* 🔑 O_NONBLOCK 模式：
		 * 如果没有按键数据，立即返回 -EAGAIN（"try again" 的意思）
		 * 应用层的 errno 会被设置为 EAGAIN
		 *
		 * ⚠️ 注意：返回 -EAGAIN 而不是 -EINVAL！
		 * -EAGAIN 是标准的"资源暂时不可用"错误码，
		 * 应用层可以据此判断"不是出错了，只是暂时没有数据"
		 */
		if(atomic_read(&dev->releasekey) == 0)	/* 没有按键按下，返回-EAGAIN */
			return -EAGAIN;
	} else {							/* ===== 阻塞访问 ===== */
		/* 如果应用层没有传 O_NONBLOCK（如普通的 open(path, O_RDWR)），
		 * 则走阻塞路径，与 14_blockio 行为一致。
		 * 这里使用了简化版的 wait_event_interruptible 宏。
		 */
		/* 加入等待队列，等待被唤醒,也就是有按键按下 */
 		ret = wait_event_interruptible(dev->r_wait, atomic_read(&dev->releasekey)); 
		if (ret) {
			goto wait_error;
		}
	}

	/* 走到这里说明有数据可读 */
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
 *
 * 🔑🔑🔑 本实验的第二个核心改动：实现 .poll 接口
 *
 * 当应用层调用 poll() 或 select() 系统调用时，内核会：
 *   1. 对每个被监视的 fd，调用其驱动的 .poll 函数
 *   2. 收集所有 .poll 返回的 mask（事件掩码）
 *   3. 如果没有任何 fd 就绪，进程在 poll_table 注册的等待队列上休眠
 *   4. 被唤醒或超时后，再次调用所有 .poll 收集最新状态
 *
 * 驱动的 .poll 函数只需做两件事：
 *   1. poll_wait()  —— 注册等待队列（不休眠！）
 *   2. 检查状态    —— 返回事件掩码
 *
 * ⚠️ 常见误区：poll_wait() 不会让进程休眠！
 *    它只是将设备的等待队列头注册到内核的 poll_table 数据结构中，
 *    告诉内核"如果没有就绪事件，请在这个队列上等待"。
 *    真正的休眠发生在内核的 do_poll() / do_select() 函数中。
 */
unsigned int imx6uirq_poll(struct file *filp, struct poll_table_struct *wait)
{
	unsigned int mask = 0;
	struct imx6uirq_dev *dev = (struct imx6uirq_dev *)filp->private_data;

	/* 步骤 1：注册等待队列
	 *
	 * poll_wait(filp, &wq_head, wait) 参数说明：
	 *   filp   ：当前文件指针
	 *   &r_wait：设备的等待队列头（与 read 中的阻塞、timer_function 中的唤醒共用）
	 *   wait   ：内核传入的 poll_table 指针
	 *
	 * 调用后，当 wake_up_interruptible(&dev->r_wait) 被执行时，
	 * 在 select/poll 中休眠的进程也会被唤醒。
	 */
	poll_wait(filp, &dev->r_wait, wait);	/* 将等待队列头添加到poll_table中 */
	
	/* 步骤 2：检查设备状态，返回事件掩码
	 *
	 * 常用掩码值：
	 *   POLLIN       —— 有数据可读（普通数据或优先数据）
	 *   POLLRDNORM   —— 有普通数据可读
	 *   POLLOUT      —— 可以写入普通数据
	 *   POLLWRNORM   —— 可以写入普通数据
	 *   POLLERR      —— 发生错误
	 *   POLLHUP      —— 设备挂断
	 *
	 * 这里返回 POLLIN | POLLRDNORM 表示"有数据可以读取"
	 */
	if(atomic_read(&dev->releasekey)) {		/* 按键按下 */
		mask = POLLIN | POLLRDNORM;			/* 返回POLLIN，表示有数据可读 */
	}
	return mask;
}

/* ===================== 设备操作函数集 =====================
 * 🔑 相比 14_blockio，新增了 .poll 成员
 */
static struct file_operations imx6uirq_fops = {
	.owner = THIS_MODULE,
	.open = imx6uirq_open,
	.read = imx6uirq_read,
	.poll = imx6uirq_poll,		/* 🔑 新增：支持 poll/select 系统调用 */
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