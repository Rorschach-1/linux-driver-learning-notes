/*
 * ============================================================================
 * 【24_ramdisk_withrequest —— Linux 块设备驱动实验（使用请求队列）】
 * ============================================================================
 *
 * 一、块设备驱动 vs 字符设备驱动
 * ──────────────────────────────
 *   在 Linux 中，驱动按数据访问方式分为三大类：
 *   1) 字符设备 (char device)：以字节流方式顺序访问（如 LED、按键、串口、触摸屏等）。
 *   2) 块设备 (block device) ：以固定大小的**块**（通常是 512 字节的"扇区"）为单位进行随机访问。
 *      典型的块设备包括硬盘、SD 卡、eMMC、U 盘、SSD 等。
 *   3) 网络设备 (network device)：通过套接字接口访问（如以太网卡、WiFi 模块）。
 *
 *   🔑 块设备与字符设备最大的区别：
 *   - 字符设备的读写请求由驱动直接处理（open/read/write/release）。
 *   - 块设备的读写请求会先经过**I/O 调度层**（如 CFQ、Deadline、NOOP 调度器），
 *     内核会对请求进行合并、排序和优化后，再交给驱动处理。
 *     这对于机械硬盘来说至关重要——合并排序后可以减少磁头寻道次数，大幅提升性能。
 *
 * 二、块设备驱动核心数据结构
 * ─────────────────────────
 *   1) 🔑 struct gendisk（通用磁盘）：
 *      - 代表一个物理磁盘设备（或虚拟磁盘设备）。
 *      - 包含磁盘名称、主设备号、次设备号、操作函数集等。
 *      - 通过 alloc_disk() 分配，add_disk() 注册到系统。
 *
 *   2) 🔑 struct request_queue（请求队列）：
 *      - 块设备的 I/O 请求排队和调度的核心。
 *      - 内核的文件系统层将读写操作转换为 struct request，放入该队列。
 *      - I/O 调度器会对队列中的请求进行合并（相邻扇区合并为一个请求）和排序（按扇区地址排序），
 *        以优化磁盘 I/O 效率。
 *      - 通过 blk_init_queue() 创建，需提供请求处理回调函数。
 *
 *   3) struct request（请求）：
 *      - 代表一次块 I/O 操作请求。
 *      - 包含：扇区起始地址、数据长度、数据方向（读/写）、bio 数据缓冲等。
 *
 *   4) struct block_device_operations（块设备操作函数集）：
 *      - 类似字符设备的 file_operations，但包含 open、release 和 getgeo（获取磁盘几何信息）等。
 *      - ⚠️ 注意：块设备的 read/write 不在这里！读写请求由请求队列的处理函数完成。
 *
 * 三、本实验原理 —— RAMDisk
 * ────────────────────────
 *   本实验使用一段内核内存（2MB）来模拟一块磁盘。
 *   这样无需真实的物理磁盘硬件，就可以学习块设备驱动的完整开发流程。
 *   - 读操作：从内存缓冲区 (ramdiskbuf) 中拷贝数据到请求的 bio 缓冲区
 *   - 写操作：从请求的 bio 缓冲区拷贝数据到内存缓冲区 (ramdiskbuf)
 *
 * 四、块设备驱动开发流程总结
 * ─────────────────────────
 *   模块加载 (init)：
 *   1. kzalloc 分配磁盘数据存储内存
 *   2. register_blkdev 注册块设备（获取主设备号）
 *   3. alloc_disk 分配 gendisk 结构
 *   4. blk_init_queue 创建请求队列并绑定请求处理函数
 *   5. 配置 gendisk（设备号、操作函数、容量等）
 *   6. add_disk 注册磁盘设备
 *
 *   模块卸载 (exit)：
 *   1. del_gendisk 删除磁盘设备
 *   2. put_disk 释放 gendisk
 *   3. blk_cleanup_queue 清理请求队列
 *   4. unregister_blkdev 注销块设备
 *   5. kfree 释放内存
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
#include <linux/genhd.h>		/* 🔑 通用磁盘 gendisk 相关定义 */
#include <linux/blkdev.h>		/* 🔑 块设备核心头文件（请求队列、request 等） */
#include <linux/hdreg.h>		/* 🔑 硬盘几何信息结构体 hd_geometry 定义 */

#include <asm/mach/map.h>
#include <asm/uaccess.h>
#include <asm/io.h>
/***************************************************************
Copyright © ALIENTEK Co., Ltd. 1998-2029. All rights reserved.
文件名		: ramdisk.c
作者	  	: 左忠凯
版本	   	: V1.0
描述	   	: 内存模拟硬盘，实现块设备驱动，本驱动使用请求队列。
其他	   	: 无
论坛 	   	: www.openedv.com
日志	   	: 初版V1.0 2020/5/22 左忠凯创建
***************************************************************/

#define RAMDISK_SIZE	(2 * 1024 * 1024) 	/* 🔑 RAMDisk 容量大小：2MB
											 *    这段内存将被用来模拟一块 2MB 的磁盘 */
#define RAMDISK_NAME	"ramdisk"			/* 磁盘设备名称，注册后会在 /dev/ramdisk 出现 */
#define RADMISK_MINOR	3					/* 🔑 gendisk 的 minors 参数：表示该磁盘支持 3 个分区
											 *    alloc_disk(3) 会创建 ramdisk (整盘)、
											 *    ramdisk1、ramdisk2 三个设备节点。
											 *    ⚠️ 注意：这不是次设备号为 3，而是"分区数量"！ */

/* RAMDisk 设备结构体
 * 🔑 将块设备驱动所需的所有资源打包在一起。
 */
struct ramdisk_dev{
	int major;					/* 主设备号（由 register_blkdev 分配） */
	unsigned char *ramdiskbuf;	/* 🔑 RAMDisk 数据存储空间指针
								 *    指向一块 2MB 的内核内存，用于模拟磁盘的数据区域。
								 *    所有的"磁盘读写"操作实际上就是对这段内存的 memcpy */
	spinlock_t lock;			/* 自旋锁：保护请求队列的并发访问 */
	struct gendisk *gendisk; 	/* 🔑 gendisk 结构：代表一个磁盘设备 */
	struct request_queue *queue;/* 🔑 请求队列：I/O 调度器将合并优化后的请求放入此队列 */

};

struct ramdisk_dev ramdisk;		/* 全局 RAMDisk 设备实例 */

/*
 * @description		: 打开块设备
 * @param - dev 	: 块设备（struct block_device）
 * @param - mode 	: 打开模式
 * @return 			: 0 成功
 *
 * 当用户空间执行 mount 或 fdisk 等操作时，内核会调用此函数。
 * 对于 RAMDisk 这样的简单设备，通常无需做特殊处理。
 */
int ramdisk_open(struct block_device *dev, fmode_t mode)
{
	printk("ramdisk open\r\n");
	return 0;
}

/*
 * @description		: 释放（关闭）块设备
 * @param - disk 	: gendisk 结构指针
 * @param - mode 	: 模式
 *
 * 当块设备的最后一个引用被释放时，内核调用此函数。
 */
void ramdisk_release(struct gendisk *disk, fmode_t mode)
{
	printk("ramdisk release\r\n");
}

/*
 * @description		: 获取磁盘几何信息（CHS 参数）
 * @param - dev 	: 块设备
 * @param - geo 	: 磁盘几何结构体指针
 * @return 			: 0 成功
 *
 * 🔑 CHS（Cylinder-Head-Sector）是机械硬盘时代的寻址方式：
 *   - Cylinder (柱面)：磁盘中同一半径的所有磁道组成一个柱面
 *   - Head (磁头)：一般每个盘面对应一个磁头
 *   - Sector (扇区)：每个磁道被分成若干扇区（通常 512 字节/扇区）
 *
 *   虽然 RAMDisk 是纯内存设备，没有真正的 CHS 概念，
 *   但 fdisk 等工具可能会查询这些信息，所以需要提供虚拟的 CHS 参数。
 *   这些值只要满足 heads × cylinders × sectors × 512 ≈ 磁盘容量即可。
 */
int ramdisk_getgeo(struct block_device *dev, struct hd_geometry *geo)
{
	/* 🔑 设置虚拟 CHS 参数（对 RAMDisk 来说只是占位值） */
	geo->heads = 2;			/* 磁头数 */
	geo->cylinders = 32;	/* 柱面数 */
	geo->sectors = RAMDISK_SIZE / (2 * 32 *512); /* 每磁道扇区数
	                         * = 2MB / (2磁头 × 32柱面 × 512字节/扇区)
	                         * = 2097152 / 32768 = 64 扇区/磁道 */
	return 0;
}

/* 
 * 🔑 块设备操作函数集 (block_device_operations)
 * 类似于字符设备的 file_operations，但不包含 read/write！
 * 块设备的读写由请求队列处理函数完成（见下方 ramdisk_request_fn）。
 */
static struct block_device_operations ramdisk_fops =
{
	.owner	 = THIS_MODULE,
	.open	 = ramdisk_open,		/* 打开设备 */
	.release = ramdisk_release,		/* 释放设备 */
	.getgeo  = ramdisk_getgeo,		/* 获取磁盘几何信息 */
};

/*
 * @description	: 处理单个 I/O 请求的数据传输
 * @param - req : 当前要处理的 I/O 请求
 *
 * 🔑 此函数完成实际的数据搬运工作：
 *   - 读请求：从 RAMDisk 内存区域拷贝数据到请求的 bio 缓冲区
 *   - 写请求：从请求的 bio 缓冲区拷贝数据到 RAMDisk 内存区域
 *
 *   对于真实的块设备（如 SD 卡），这里会替换为 DMA 传输或寄存器操作。
 *   对于 RAMDisk，直接使用 memcpy 即可。
 */
static void ramdisk_transfer(struct request *req)
{	
	/* 🔑 blk_rq_pos(req) 返回请求的起始扇区号（扇区编号，每扇区 512 字节）
	 *    左移 9 位（即 ×512）将扇区地址转换为字节地址。
	 *    例如：扇区 4 → 字节偏移 4 × 512 = 2048
	 */
	unsigned long start = blk_rq_pos(req) << 9;
	
	/* blk_rq_cur_bytes(req) 返回当前请求段的数据大小（字节） */
	unsigned long len  = blk_rq_cur_bytes(req);

	/* 🔑 bio_data(req->bio) 获取 bio 中的数据缓冲区指针：
	 *   - 对于读请求：此缓冲区用于接收从"磁盘"读取的数据
	 *   - 对于写请求：此缓冲区中存放着要写入"磁盘"的数据
	 */
	void *buffer = bio_data(req->bio);		
	
	if(rq_data_dir(req) == READ) 		/* 🔑 判断请求方向为读 */
		memcpy(buffer, ramdisk.ramdiskbuf + start, len);
		/* 读操作：从 RAMDisk 内存的指定偏移处拷贝数据到缓冲区 */
	else if(rq_data_dir(req) == WRITE) 	/* 🔑 判断请求方向为写 */
		memcpy(ramdisk.ramdiskbuf + start, buffer, len);
		/* 写操作：从缓冲区拷贝数据到 RAMDisk 内存的指定偏移处 */

}

/*
 * @description	: 🔑 请求队列处理函数（核心回调函数）
 * @param - q 	: 请求队列
 *
 * ⚠️ 重要：此函数在自旋锁保护下被调用（blk_init_queue 创建队列时传入的锁），
 *          因此此函数中**不能睡眠**！
 *
 * 工作流程：
 * 1. 从请求队列中取出第一个请求（blk_fetch_request）
 * 2. 调用 ramdisk_transfer 完成数据传输
 * 3. 调用 __blk_end_request_cur 结束当前请求的处理
 *    - 如果该请求还有未完成的段，返回 true，继续处理
 *    - 如果该请求已全部完成，返回 false，取下一个请求
 * 4. 重复直到队列为空
 */
void ramdisk_request_fn(struct request_queue *q)
{
	int err = 0;
	struct request *req;

	/* 🔑 从请求队列中获取第一个待处理的请求 */
	req = blk_fetch_request(q);
	while(req != NULL) {

		/* 针对当前请求执行实际的数据传输操作 */
		ramdisk_transfer(req);

		/* 🔑 __blk_end_request_cur：完成当前请求的当前数据段
		 *   返回 false：表示整个请求已处理完毕 → 获取队列中的下一个请求
		 *   返回 true ：表示请求中还有未处理的数据段 → 继续处理当前请求
		 */
		if (!__blk_end_request_cur(req, err))
			req = blk_fetch_request(q);
	}
}


/* ===================== 驱动入口函数 =====================
 *
 * 🔑 块设备驱动的初始化流程：
 *   1. 分配 RAMDisk 数据存储内存
 *   2. 注册块设备（获取主设备号）
 *   3. 分配 gendisk 结构
 *   4. 创建请求队列
 *   5. 配置 gendisk 属性
 *   6. 注册磁盘到系统
 */
static int __init ramdisk_init(void)
{
	int ret = 0;
	printk("ramdisk init\r\n");

	/* 第 1 步：🔑 分配 RAMDisk 数据存储内存 (2MB)
	 *   kzalloc：分配内核内存并清零。GFP_KERNEL 表示可以睡眠等待内存分配。
	 *   这块内存就是我们"虚拟磁盘"的全部数据区域。
	 */
	ramdisk.ramdiskbuf = kzalloc(RAMDISK_SIZE, GFP_KERNEL);
	if(ramdisk.ramdiskbuf == NULL) {
		ret = -EINVAL;
		goto ram_fail;
	}

	/* 第 2 步：初始化自旋锁
	 *   自旋锁用于保护请求队列的并发访问。
	 *   blk_init_queue 需要传入此锁，内核在调用请求处理函数前会自动获取该锁。
	 */
	spin_lock_init(&ramdisk.lock);

	/* 第 3 步：🔑 注册块设备（获取主设备号）
	 *   register_blkdev(0, name)：第一个参数为 0 表示由内核自动分配主设备号。
	 *   返回分配的主设备号（正数），失败返回负值。
	 *   ⚠️ register_blkdev 只是向内核注册块设备名称和主设备号的映射关系，
	 *      真正的磁盘设备需要通过 add_disk() 来注册。
	 */
	ramdisk.major = register_blkdev(0, RAMDISK_NAME);
	if(ramdisk.major < 0) {
		goto register_blkdev_fail;
	}  
	printk("ramdisk major = %d\r\n", ramdisk.major);

	/* 第 4 步：🔑 分配并初始化 gendisk 结构
	 *   alloc_disk(minors)：参数 minors 指定该磁盘支持的分区数量。
	 *   RADMISK_MINOR = 3，意味着可以有 3 个分区（ramdisk1、ramdisk2、ramdisk3）。
	 *   ⚠️ 次设备号范围：first_minor 到 first_minor + minors - 1。
	 */
	ramdisk.gendisk = alloc_disk(RADMISK_MINOR);
	if(!ramdisk.gendisk) {
		ret = -EINVAL;
		goto gendisk_alloc_fail;
	}

	/* 第 5 步：🔑 创建并初始化请求队列
	 *   blk_init_queue(request_fn, lock)：
	 *   - request_fn：请求处理回调函数（ramdisk_request_fn）
	 *   - lock：保护队列的自旋锁
	 *
	 *   🔑 请求队列是块设备驱动的核心：
	 *   上层文件系统的读写请求 → I/O 调度器合并排序 → 放入请求队列 → 驱动的 request_fn 处理
	 */
	ramdisk.queue = blk_init_queue(ramdisk_request_fn, &ramdisk.lock);
	if(!ramdisk.queue) {
		ret = EINVAL;
		goto blk_init_fail;
	}

	/* 第 6 步：🔑 配置 gendisk 并注册磁盘 */
	ramdisk.gendisk->major = ramdisk.major;		/* 设置主设备号 */
	ramdisk.gendisk->first_minor = 0;			/* 起始次设备号为 0 */
	ramdisk.gendisk->fops = &ramdisk_fops; 		/* 绑定块设备操作函数集 */
	ramdisk.gendisk->private_data = &ramdisk;	/* 设置私有数据（指向设备结构体） */
	ramdisk.gendisk->queue = ramdisk.queue;		/* 🔑 绑定请求队列到磁盘 */
	sprintf(ramdisk.gendisk->disk_name, RAMDISK_NAME); /* 设置磁盘名称 */

	/* 🔑 set_capacity：设置磁盘容量，单位为扇区数（每扇区 512 字节）
	 *   2MB / 512 = 4096 个扇区
	 */
	set_capacity(ramdisk.gendisk, RAMDISK_SIZE/512);

	/* 🔑 add_disk：向内核注册磁盘设备
	 *   调用后，/dev/ramdisk 设备节点会自动创建。
	 *   此时用户空间可以对其进行分区 (fdisk)、格式化 (mkfs) 和挂载 (mount) 操作。
	 */
	add_disk(ramdisk.gendisk);

	return 0;

/* 🔑 错误处理：逆序释放已分配的资源（goto 反初始化模式）
 *    这是 Linux 内核中标准的错误处理模式：
 *    在 init 函数中，如果某一步失败，则跳转到对应的标签处，
 *    从失败点开始逆序释放之前成功分配的所有资源，避免内存泄漏。
 */
blk_init_fail:
	put_disk(ramdisk.gendisk);			/* 释放 gendisk 引用计数 */
	//del_gendisk(ramdisk.gendisk);
gendisk_alloc_fail:
	unregister_blkdev(ramdisk.major, RAMDISK_NAME);	/* 注销块设备 */
register_blkdev_fail:
	kfree(ramdisk.ramdiskbuf); 			/* 释放 RAMDisk 内存 */
ram_fail:
	return ret;
}

/* ===================== 驱动出口函数 =====================
 *
 * 🔑 块设备驱动的卸载流程（与初始化流程严格逆序）：
 *   1. del_gendisk → 从系统中删除磁盘
 *   2. put_disk → 释放 gendisk 结构的引用计数
 *   3. blk_cleanup_queue → 清理并销毁请求队列
 *   4. unregister_blkdev → 注销块设备号
 *   5. kfree → 释放 RAMDisk 数据内存
 */
static void __exit ramdisk_exit(void)
{
	printk("ramdisk exit\r\n");

	/* 🔑 第 1 步：从系统中删除磁盘设备
	 *   del_gendisk 会移除 /dev/ramdisk 设备节点，
	 *   并通知内核该磁盘不再可用 */
	del_gendisk(ramdisk.gendisk);

	/* 第 2 步：释放 gendisk 结构的引用计数
	 *   当引用计数降为 0 时，gendisk 结构体内存会被自动释放 */
	put_disk(ramdisk.gendisk);

	/* 🔑 第 3 步：清理请求队列
	 *   blk_cleanup_queue 会等待队列中所有请求处理完毕后销毁队列 */
	blk_cleanup_queue(ramdisk.queue);

	/* 第 4 步：注销块设备号映射关系 */
	unregister_blkdev(ramdisk.major, RAMDISK_NAME);

	/* 第 5 步：释放 RAMDisk 数据存储内存 */
	kfree(ramdisk.ramdiskbuf); 
}

module_init(ramdisk_init);
module_exit(ramdisk_exit);
MODULE_LICENSE("GPL");
MODULE_AUTHOR("zuozhongkai");

