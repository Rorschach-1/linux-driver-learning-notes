/*
 * ============================================================================
 * 【14_blockio —— 阻塞 IO 驱动实验】
 * ============================================================================
 *
 * 一、实验目的
 * ──────────
 *   在前一个实验 13_irq 中，我们的应用层使用了一个 while(1) 死循环不停地调用
 *   read() 去轮询按键状态。这种"非阻塞轮询"方式会让进程一直占用 CPU 资源，
 *   即使没有按键按下也在不停地执行，效率极低。
 *
 *   本实验引入 **阻塞 IO（Blocking I/O）** 机制：
 *   当没有按键事件发生时，read() 函数会让调用进程 **进入休眠状态**，
 *   直到按键事件发生（中断触发 → 定时器消抖 → 唤醒进程），进程才被唤醒
 *   继续执行 read() 后续代码。这样 CPU 就可以去执行其他任务，大大提高了效率。
 *
 * 二、核心知识点：Linux 等待队列（Wait Queue）
 * ──────────────────────────────────────────────
 *   等待队列是 Linux 内核中实现阻塞 IO 的核心机制，包含两个关键数据结构：
 *
 *   1) wait_queue_head_t  —— 等待队列头
 *      · 每个需要阻塞等待的资源/事件，都需要一个"等待队列头"
 *      · 初始化方式：init_waitqueue_head(&wq_head)
 *
 *   2) wait_queue_t       —— 等待队列项（等待队列元素）
 *      · 代表一个正在等待的进程
 *      · 创建方式：DECLARE_WAITQUEUE(name, tsk) ← tsk 通常传 current
 *
 *   阻塞流程（手动方式，本实验采用）：
 *   ┌──────────────────────────────────────────────────────────┐
 *   │ 1. DECLARE_WAITQUEUE(wait, current) —— 创建等待队列项    │
 *   │ 2. add_wait_queue(头, &wait)        —— 加入等待队列       │
 *   │ 3. __set_current_state(TASK_INTERRUPTIBLE) —— 标记可中断  │
 *   │ 4. schedule()                       —— 主动让出 CPU 休眠  │
 *   │    ↓ ↓ ↓ (进程在此休眠，直到被唤醒) ↓ ↓ ↓                │
 *   │ 5. 被唤醒后检查：signal_pending(current)?               │
 *   │    · 是：被信号唤醒 → 返回 -ERESTARTSYS                 │
 *   │    · 否：被数据唤醒 → 正常读取数据                       │
 *   │ 6. __set_current_state(TASK_RUNNING) —— 恢复为运行态     │
 *   │ 7. remove_wait_queue(头, &wait)     —— 从队列中移除       │
 *   └──────────────────────────────────────────────────────────┘
 *
 *   唤醒方式（在定时器回调中执行）：
 *   · wake_up(&wq_head)                —— 唤醒所有进程
 *   · wake_up_interruptible(&wq_head)  —— 只唤醒 TASK_INTERRUPTIBLE 进程
 *
 *   ⚠️ 注意：
 *   · 如果设置的状态是 TASK_INTERRUPTIBLE，必须用 wake_up_interruptible 唤醒
 *   · 如果设置的状态是 TASK_UNINTERRUPTIBLE，用 wake_up 唤醒
 *   · TASK_INTERRUPTIBLE 状态下，进程可以被信号（如 Ctrl+C → SIGINT）唤醒
 *
 *   简化写法（代码中被 #if 0 注释掉的部分）：
 *   · wait_event_interruptible(wq_head, condition)
 *   · 这个宏把上述步骤 1~7 全部封装好了，condition 为真时立即返回，为假时休眠
 *   · 返回 0 表示 condition 满足而唤醒；返回 -ERESTARTSYS 表示被信号唤醒
 *
 * 三、整体架构图
 * ──────────────
 *
 *   ┌───────────────────────────────────────────────────────┐
 *   │                      应用层                           │
 *   │   while(1) { read(fd, &data, 1); }                   │
 *   │   → read() 调用会阻塞，进程休眠，不占 CPU             │
 *   └────────────────────┬──────────────────────────────────┘
 *                        │ read() 系统调用
 *                        ▼
 *   ┌────────────────────────────────────────────────────────┐
 *   │              imx6uirq_read() 驱动层                    │
 *   │  检查 releasekey：                                     │
 *   │    · == 0（无按键）→ 加入等待队列 → schedule() 休眠    │
 *   │    · != 0（有按键）→ 读取键值 → copy_to_user → return  │
 *   └────────────────────┬──────────────────────────────────┘
 *                        │ 中断触发后的唤醒路径
 *                        ▼
 *   ┌────────────────────────────────────────────────────────┐
 *   │   key0_handler() → mod_timer(10ms) → timer_function() │
 *   │   timer_function()：                                   │
 *   │     · 确认按键状态，设置 keyvalue / releasekey          │
 *   │     · wake_up_interruptible(&r_wait) 唤醒休眠进程      │
 *   └────────────────────────────────────────────────────────┘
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
#include <asm/mach/map.h>
#include <asm/uaccess.h>
#include <asm/io.h>
/***************************************************************
Copyright © ALIENTEK Co., Ltd. 1998-2029. All rights reserved.
文件名		: block.c
作者	  	: 左忠凯
版本	   	: V1.0
描述	   	: 阻塞IO访问
其他	   	: 无
论坛 	   	: www.openedv.com
日志	   	: 初版V1.0 2019/7/26 左忠凯创建
***************************************************************/
#define IMX6UIRQ_CNT		1			/* 设备号个数 	*/
#define IMX6UIRQ_NAME		"blockio"	/* 名字 		*/
#define KEY0VALUE			0X01		/* KEY0按键值 	*/
#define INVAKEY				0XFF		/* 无效的按键值 */
#define KEY_NUM				1			/* 按键数量 	*/

/* ===================== 中断IO描述结构体 =====================
 * 与 13_irq 完全相同，用于描述一个按键相关的所有信息
 */
struct irq_keydesc {
	int gpio;								/* 按键使用的 GPIO 编号 */
	int irqnum;								/* 该 GPIO 对应的中断号 */
	unsigned char value;					/* 按键对应的键值（用于上报给应用层） */
	char name[10];							/* 中断名称，用于 /proc/interrupts 显示 */
	irqreturn_t (*handler)(int, void *);	/* 中断服务函数指针（回调函数） */
};

/* ===================== 设备结构体 =====================
 * 🔑 相比 13_irq，新增了一个关键成员：wait_queue_head_t r_wait
 *    这就是"等待队列头"，用于实现阻塞 IO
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

	/* 🔑🔑🔑 本实验新增：读等待队列头 🔑🔑🔑
	 *
	 * wait_queue_head_t 是等待队列的管理结构，内部包含：
	 *   - spinlock_t lock  ：保护队列操作的自旋锁
	 *   - struct list_head task_list ：等待进程的链表
	 *
	 * 所有在 read() 中等待按键事件的进程，都会被挂到这个队列上
	 */
	wait_queue_head_t r_wait;	/* 读等待队列头 */
};

struct imx6uirq_dev imx6uirq;	/* 全局设备实例 */

/* ===================== 中断服务函数 =====================
 * 与 13_irq 相同：当按键触发中断（上升沿 or 下降沿），启动一个 10ms
 * 的定时器来消抖。真正的按键处理在定时器回调 timer_function 中完成。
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
 * 与 13_irq 基本相同，但增加了一个关键步骤：
 * 🔑 唤醒在等待队列中休眠的进程
 *
 * 执行上下文：软中断（softirq / timer 上下文），不可休眠
 *
 * 流程：
 * 1) 读取按键 GPIO 电平值
 * 2) 根据电平设置 keyvalue 和 releasekey
 * 3) 如果完成了一次完整按键（按下→释放），调用 wake_up_interruptible()
 *    唤醒在 r_wait 上休眠的进程，让它们继续 read() 操作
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
		/* 松开时将最高位 bit7 置 1，用于区分"按下"和"释放"事件
		 * 例如：按下时 keyvalue = 0x01，释放时 keyvalue = 0x81
		 */
		atomic_set(&dev->keyvalue, 0x80 | keydesc->value);
		atomic_set(&dev->releasekey, 1);	/* 标记松开按键，即完成一次完整的按键过程 */
	}               

	/* ===== 🔑🔑🔑 唤醒在等待队列中休眠的进程 🔑🔑🔑 =====
	 *
	 * 只有完成了一次完整的按键过程（按下→释放），才去唤醒进程。
	 * 这是"生产者-消费者"模型：
	 *   - 生产者：定时器回调（此处）—— 产生按键数据，唤醒消费者
	 *   - 消费者：imx6uirq_read() —— 等待按键数据，被唤醒后消费数据
	 *
	 * wake_up_interruptible() vs wake_up()：
	 *   · wake_up()              ：唤醒所有状态的进程
	 *   · wake_up_interruptible()：只唤醒 TASK_INTERRUPTIBLE 状态的进程
	 *   因为我们在 read() 中将进程设置为 TASK_INTERRUPTIBLE，所以此处
	 *   必须使用 wake_up_interruptible() 来匹配
	 */
	if(atomic_read(&dev->releasekey)) {	/* 完成一次按键过程 */
		/* wake_up(&dev->r_wait); */
		wake_up_interruptible(&dev->r_wait);
	}
}

/* ===================== 按键 IO 初始化 =====================
 * 与 13_irq 基本相同，但在最后新增了等待队列头的初始化
 */
static int keyio_init(void)
{
	unsigned char i = 0;
	char name[10];
	int ret = 0;
	
	/* 1. 从设备树中查找 /key 节点 */
	imx6uirq.nd = of_find_node_by_path("/key");
	if (imx6uirq.nd== NULL){
		printk("key node not find!\r\n");
		return -EINVAL;
	} 

	/* 2. 提取 GPIO 编号 */
	for (i = 0; i < KEY_NUM; i++) {
		imx6uirq.irqkeydesc[i].gpio = of_get_named_gpio(imx6uirq.nd ,"key-gpio", i);
		if (imx6uirq.irqkeydesc[i].gpio < 0) {
			printk("can't get key%d\r\n", i);
		}
	}
	
	/* 3. 初始化 GPIO 并配置为中断模式 */
	for (i = 0; i < KEY_NUM; i++) {
		memset(imx6uirq.irqkeydesc[i].name, 0, sizeof(name));	/* 缓冲区清零 */
		sprintf(imx6uirq.irqkeydesc[i].name, "KEY%d", i);		/* 组合名字 */
		gpio_request(imx6uirq.irqkeydesc[i].gpio, name);
		gpio_direction_input(imx6uirq.irqkeydesc[i].gpio);	
		imx6uirq.irqkeydesc[i].irqnum = irq_of_parse_and_map(imx6uirq.nd, i);
#if 0
		/* 另一种获取中断号的方式：通过 GPIO 号反查中断号 */
		imx6uirq.irqkeydesc[i].irqnum = gpio_to_irq(imx6uirq.irqkeydesc[i].gpio);
#endif
	}

	/* 4. 申请中断 */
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

	/* 5. 创建定时器（用于消抖） */
     init_timer(&imx6uirq.timer);
     imx6uirq.timer.function = timer_function;

	/* ===== 🔑🔑🔑 6. 初始化等待队列头（本实验核心新增） 🔑🔑🔑 =====
	 *
	 * init_waitqueue_head() 初始化等待队列头结构体：
	 *   - 初始化内部的自旋锁（用于保护队列的并发操作）
	 *   - 初始化内部的链表头（用于挂载等待进程）
	 *
	 * 必须在使用等待队列之前调用此函数！
	 * 也可以使用静态初始化宏：DECLARE_WAIT_QUEUE_HEAD(name)
	 */
	init_waitqueue_head(&imx6uirq.r_wait);
	return 0;
}

/* ===================== open 函数 ===================== */
static int imx6uirq_open(struct inode *inode, struct file *filp)
{
	filp->private_data = &imx6uirq;	/* 设置私有数据 */
	return 0;
}

/* ===================== read 函数 —— 🔑 阻塞 IO 核心 =====================
 *
 * 本函数是整个实验的灵魂，实现了 **阻塞读取** 逻辑。
 * 当没有按键数据时，进程不再忙等，而是进入休眠，直到有数据或信号唤醒。
 *
 * 🔑 两种实现方式对比：
 *
 * ┌─────────────────────────────────────────────────────────────────────┐
 * │ 方式一：wait_event_interruptible() 宏（简化封装，被 #if 0 注释）    │
 * │ ─────────────────────────────────────────────────────────────────── │
 * │ ret = wait_event_interruptible(dev->r_wait,                       │
 * │                atomic_read(&dev->releasekey));                     │
 * │                                                                    │
 * │ · condition = atomic_read(&dev->releasekey)                       │
 * │ · condition 为真 → 立即返回 0，不休眠                              │
 * │ · condition 为假 → 进程休眠，直到：                                │
 * │   a) condition 变为真且被 wake_up_interruptible 唤醒 → 返回 0      │
 * │   b) 被信号唤醒 → 返回 -ERESTARTSYS                               │
 * │ · 优点：代码简洁，不容易出错                                       │
 * │ · 缺点：灵活性较低                                                 │
 * ├─────────────────────────────────────────────────────────────────────┤
 * │ 方式二：手动操作等待队列（本实验实际使用的方式）                     │
 * │ ─────────────────────────────────────────────────────────────────── │
 * │ 1. DECLARE_WAITQUEUE(wait, current)                               │
 * │ 2. add_wait_queue(&dev->r_wait, &wait)                            │
 * │ 3. __set_current_state(TASK_INTERRUPTIBLE)                        │
 * │ 4. schedule()                                                      │
 * │ 5. signal_pending(current) 检查                                    │
 * │ 6. __set_current_state(TASK_RUNNING)                              │
 * │ 7. remove_wait_queue(&dev->r_wait, &wait)                         │
 * │ · 优点：完全控制每一步，可以在各阶段插入自定义逻辑                  │
 * │ · 缺点：代码较长，容易遗漏恢复状态/移除队列                        │
 * └─────────────────────────────────────────────────────────────────────┘
 */
static ssize_t imx6uirq_read(struct file *filp, char __user *buf, size_t cnt, loff_t *offt)
{
	int ret = 0;
	unsigned char keyvalue = 0;
	unsigned char releasekey = 0;
	struct imx6uirq_dev *dev = (struct imx6uirq_dev *)filp->private_data;

#if 0
	/* ===== 方式一：使用 wait_event_interruptible 宏 =====
	 * 功能等价于下面的手动方式，但更简洁。
	 * wait_event_interruptible(wq_head, condition) 展开后大致为：
	 *   while (!condition) {
	 *       DECLARE_WAITQUEUE(wait, current);
	 *       add_wait_queue(&wq_head, &wait);
	 *       set_current_state(TASK_INTERRUPTIBLE);
	 *       schedule();
	 *       remove_wait_queue(&wq_head, &wait);
	 *       if (signal_pending(current)) return -ERESTARTSYS;
	 *   }
	 *   return 0;
	 */
	/* 加入等待队列，等待被唤醒,也就是有按键按下 */
 	ret = wait_event_interruptible(dev->r_wait, atomic_read(&dev->releasekey)); 
	if (ret) {
		goto wait_error;
	} 
#endif

	/* ===== 方式二：手动操作等待队列（实际使用） ===== */

	/* 步骤 1：创建一个等待队列项（wait_queue_t）
	 * DECLARE_WAITQUEUE 宏会创建一个名为 wait 的等待队列元素，
	 * 并将它与当前进程（current 宏，指向当前 task_struct）关联。
	 * 此时 wait 还没有加入任何队列，只是"声明"了。
	 */
	DECLARE_WAITQUEUE(wait, current);	/* 定义一个等待队列 */

	if(atomic_read(&dev->releasekey) == 0) {	/* 没有按键按下，需要休眠等待 */

		/* 步骤 2：将等待队列项添加到等待队列头
		 * 把当前进程挂到 r_wait 队列上，之后 wake_up_interruptible()
		 * 就能遍历这个队列找到并唤醒我们。
		 */
		add_wait_queue(&dev->r_wait, &wait);	/* 将等待队列添加到等待队列头 */

		/* 步骤 3：设置当前进程状态为 TASK_INTERRUPTIBLE
		 * TASK_INTERRUPTIBLE：可被信号和 wake_up_interruptible 唤醒
		 * TASK_UNINTERRUPTIBLE：只能被 wake_up 唤醒，信号无法打断
		 *
		 * __set_current_state() vs set_current_state()：
		 *   - set_current_state()  带内存屏障（smp_store_mb），更安全
		 *   - __set_current_state() 无内存屏障，性能稍好
		 *   在单核场景下两者效果相同，多核建议用 set_current_state()
		 */
		__set_current_state(TASK_INTERRUPTIBLE);/* 设置任务状态 */

		/* 步骤 4：主动让出 CPU，触发调度器
		 * schedule() 是内核调度器入口。调用后当前进程会被调度出去，
		 * CPU 转而执行其他就绪进程。当前进程在此"休眠/阻塞"。
		 *
		 * ⚠️ 注意：schedule() 返回时，意味着当前进程已被唤醒：
		 *   - 要么是 wake_up_interruptible() 唤醒（按键事件）
		 *   - 要么是收到信号唤醒（如 Ctrl+C）
		 */
		schedule();							/* 进行一次任务切换 */

		/* 步骤 5：被唤醒后检查唤醒原因
		 * signal_pending(current) 检查当前进程是否有待处理的信号。
		 *
		 * 如果是信号唤醒（如用户按 Ctrl+C），则：
		 *   - 返回 -ERESTARTSYS 告诉内核"系统调用被信号打断"
		 *   - 内核会根据信号处理方式决定是否自动重启系统调用
		 *
		 * 如果不是信号唤醒，则说明是 wake_up_interruptible() 唤醒，
		 * 即有按键数据可读。
		 */
		if(signal_pending(current))	{			/* 判断是否为信号引起的唤醒 */
			ret = -ERESTARTSYS;
			goto wait_error;
		}

		/* 步骤 6：恢复为运行态 */
		__set_current_state(TASK_RUNNING);      /* 将当前任务设置为运行状态 */

		/* 步骤 7：从等待队列中移除
		 * ⚠️ 非常重要！如果不移除，等待队列头中会留下已经不需要等待的进程，
		 *    下次 wake_up 时会尝试唤醒一个已经在运行的进程，导致异常。
		 */
	    remove_wait_queue(&dev->r_wait, &wait);    /* 将对应的队列项从等待队列头删除 */
	}

	/* ===== 被唤醒后（或无需等待时），读取按键数据 ===== */
	keyvalue = atomic_read(&dev->keyvalue);
	releasekey = atomic_read(&dev->releasekey);

	if (releasekey) { /* 有按键按下 */	
		if (keyvalue & 0x80) {
			/* bit7 为 1 表示这是"释放"事件
			 * 清除 bit7 后得到实际键值，传给用户空间
			 */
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
	/* 异常退出路径：
	 * 确保进程状态被恢复为 TASK_RUNNING，并从等待队列中移除。
	 * 如果不这样做，进程可能永远处于 TASK_INTERRUPTIBLE 状态。
	 */
	set_current_state(TASK_RUNNING);		/* 设置任务为运行态 */
	remove_wait_queue(&dev->r_wait, &wait);	/* 将等待队列移除 */
	return ret;

data_error:
	return -EINVAL;
}

/* ===================== 设备操作函数集 =====================
 * 只实现了 open 和 read，没有 write（按键是输入设备，不需要写操作）
 */
static struct file_operations imx6uirq_fops = {
	.owner = THIS_MODULE,
	.open = imx6uirq_open,
	.read = imx6uirq_read,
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
		
	/* 5、初始化按键（包含中断、定时器、等待队列的初始化） */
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
		
	/* 释放中断和 GPIO */	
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