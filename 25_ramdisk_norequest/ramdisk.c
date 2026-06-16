/*
 * ============================================================================
 * 【25_ramdisk_norequest —— Linux 块设备驱动实验（使用“制造请求”不使用请求队列）】
 * ============================================================================
 *
 * 一、有请求队列 vs 无请求队列（制造请求）
 * ──────────────────────────────────────
 *   在 Linux 块设备驱动中，主要有两种 I/O 请求处理模式：
 *
 *   1) 🔑 有请求队列模式 (Experiment 24)
 *      - 适用于机械硬盘 (HDD)、光盘等高延迟的慢速旋转存储介质。
 *      - 过程：I/O 请求由内核文件系统发起 -> 放入内核 I/O 调度器（请求队列） -> 
 *             调度器对相邻扇区请求进行合并、根据磁头寻道方向进行排序 -> 
 *             调用驱动注册的 request_fn 处理。
 *      - 优点：极大减少机械硬盘的磁头移动，提高吞吐率。
 *      - 缺点：对快速设备（如 SSD、RAMDisk、eMMC）来说，调度队列的软件开销（CPU 占用、锁争用、上下文切换）
 *             反而会成为系统性能的瓶颈。
 *
 *   2) 🔑 无请求队列模式 (制造请求 / Make Request) (本实验)
 *      - 适用于 RAMDisk、ZRAM、SSD、eMMC、SD 卡以及 NVMe 磁盘等低延迟、高并发随机读写性能的非易失/易失存储介质。
 *      - 过程：I/O 请求由内核文件系统发起 -> 绕过 I/O 调度器 -> 直接调用驱动注册的 make_request_fn
 *             在当前上下文中同步处理 `struct bio` 结构。
 *      - 优点：免去了 I/O 调度层的排队、合并、排序算法开销，大幅降低内核态延迟，极大提高随机读写吞吐量。
 *      - 缺点：由于没有任何合并与排序，机械硬盘使用该模式将导致严重的磁头寻道延迟，性能急剧下降。
 *
 * 二、制造请求模式的核心数据结构
 * ─────────────────────────────
 *   1) 🔑 struct bio：
 *      - 块 I/O 操作的基本单元，代表了上层发起的一个或多个连续扇区的 I/O 事务。
 *      - 它独立于驱动，连接了上层文件系统和底层块驱动。
 *      - 包含一个或多个内存片段（segment），每个片段由 `struct bio_vec` 表示。
 *      
 *   2) struct bio_vec：
 *      - 表示一个物理内存片段。
 *      - 包含：
 *        - `bv_page`：指向该片段所在物理内存页的 `struct page` 指针。
 *        - `bv_len`：数据传输的字节长度。
 *        - `bv_offset`：数据在该物理页内的起始字节偏移量。
 *
 *   3) struct bvec_iter：
 *      - bio 迭代器，用于在遍历 bio 中的物理段时记录当前迭代的上下文（如当前扇区、大小、偏移等）。
 *
 * 三、本实验“制造请求”处理流程
 * ───────────────────────────
 *   在 `ramdisk_make_request_fn` 回调中：
 *   1. 根据 `bio->bi_iter.bi_sector` 取得本次 I/O 事务的起始磁盘扇区号，乘以 512（左移 9 位）计算出 RAMDisk 内存的绝对偏移地址。
 *   2. 使用 `bio_for_each_segment` 宏遍历该 bio 包含的所有 `bio_vec` 片段。
 *   3. 对每个片段，使用 `page_address` 获取物理页的内核虚拟地址，加上页内偏移量 `bv_offset`，得到对应的数据缓冲区地址 `ptr`。
 *   4. 根据 `bio_data_dir(bio)` 返回的读/写方向，使用 `memcpy` 进行内存拷贝：
 *      - READ  -> 从 RAMDisk 内存拷贝至 `ptr`
 *      - WRITE -> 从 `ptr` 拷贝至 RAMDisk 内存
 *   5. 累加本次片段的长度 `bv_len`，以便更新下一个片段的目标磁盘偏移。
 *   6. 数据拷贝完毕后，设置 bio 标志位为成功，并调用 `bio_endio(bio, 0)` 通知内核此 bio 请求处理完成。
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
#include <linux/blkdev.h>		/* 🔑 块设备核心头文件（请求队列、request 描述等） */
#include <linux/hdreg.h>		/* 🔑 硬盘几何信息结构体 hd_geometry 定义 */

#include <asm/mach/map.h>
#include <asm/uaccess.h>
#include <asm/io.h>

/***************************************************************
Copyright © ALIENTEK Co., Ltd. 1998-2029. All rights reserved.
文件名		: ramdisk.c
作者	  	: 左忠凯
版本	   	: V1.0
描述	   	: 内存模拟硬盘，实现块设备驱动，本驱动使用"制造请求"。
 		   : 参考：drivers/block/zram/zram_drv.c 
其他	   	: 无
论坛 	   	: www.openedv.com
日志	   	: 初版V1.0 2020/5/22 左忠凯创建
***************************************************************/

#define RAMDISK_SIZE	(2 * 1024 * 1024) 	/* 🔑 RAMDisk 容量大小：2MB */
#define RAMDISK_NAME	"ramdisk"			/* 磁盘设备名称，注册后会在 /dev/ramdisk 出现 */
#define RADMISK_MINOR	3					/* 🔑 支持的磁盘分区数量
											 *    alloc_disk(3) 会分配主设备号下支持最大 3 个分区。 */

/* ramdisk设备结构体 */
struct ramdisk_dev{
	int major;					/* 主设备号 */
	unsigned char *ramdiskbuf;	/* 🔑 RAMDisk 内存空间指针，用于模拟块设备数据区域 */
	spinlock_t lock;			/* 自旋锁 */
	struct gendisk *gendisk; 	/* 🔑 gendisk 结构，代表一个磁盘设备 */
	struct request_queue *queue;/* 🔑 请求队列：在“制造请求”模式下也必须分配，但它仅起承载作用，不参与调度 */
};

struct ramdisk_dev ramdisk;		/* 全局 ramdisk 设备实例 */

/*
 * @description		: 打开块设备
 * @param - dev 	: 块设备
 * @param - mode 	: 打开模式
 * @return 			: 0 成功
 */
int ramdisk_open(struct block_device *dev, fmode_t mode)
{
	printk("ramdisk open\r\n");
	return 0;
}

/*
 * @description		: 释放块设备
 * @param - disk 	: gendisk 结构指针
 * @param - mode 	: 模式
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
 */
int ramdisk_getgeo(struct block_device *dev, struct hd_geometry *geo)
{
	/* 这是相对于机械硬盘的寻址概念，虽然 RAMDisk 是内存，但也需要向应用工具（如 fdisk）汇报虚拟参数 */
	geo->heads = 2;			/* 磁头数 */
	geo->cylinders = 32;	/* 柱面数 */
	geo->sectors = RAMDISK_SIZE / (2 * 32 * 512); /* 每磁道扇区数：计算所得 */
	return 0;
}

/* 
 * 🔑 块设备操作函数集 (block_device_operations)
 * 类似于字符设备的 file_operations，但块设备的读写不在此处定义。
 */
static struct block_device_operations ramdisk_fops =
{
	.owner	 = THIS_MODULE,
	.open	 = ramdisk_open,
	.release = ramdisk_release,
	.getgeo  = ramdisk_getgeo,
};

/*
 * @description	: 🔑 “制造请求”函数（不使用请求队列）
 * @param - q 	: 请求队列（仅用于接口适配）
 * @param - bio : 当前的 bio 请求结构
 * @return 		: 无
 *
 * 该回调函数由内核的 submit_bio 直接调用，绕过了标准的 I/O 调度层。
 * 它必须自己遍历 bio 中的段（bio_vec），直接将数据读取/写入硬件介质。
 */
void ramdisk_make_request_fn(struct request_queue *q, struct bio *bio)
{
	int offset;
	struct bio_vec bvec;
	struct bvec_iter iter;
	unsigned long len = 0;

	/* 🔑 bio->bi_iter.bi_sector 表示该 bio 块操作的起始扇区号（块设备扇区通常为 512 字节）
	 *    乘以 512（即左移 9 位），转换为字节偏移地址 */
	offset = (bio->bi_iter.bi_sector) << 9;

	/* 🔑 bio_for_each_segment 宏遍历当前 bio 的每一个内存段（bio_vec）。
	 *    - bvec：每次遍历得到的 struct bio_vec，代表当前内存段
	 *    - bio ：指向当前的 bio 结构体
	 *    - iter：保存迭代状态的 struct bvec_iter 变量
	 */
	bio_for_each_segment(bvec, bio, iter){
		/* 🔑 获取当前内存段的虚拟地址：
		 *    1. bvec.bv_page 指向当前物理内存页的 struct page。
		 *    2. page_address(bvec.bv_page) 返回该物理页对应的内核虚拟基地址。
		 *    3. 加上该页的页内偏移 bv_offset，即为内核中该段缓冲区的实际首地址 ptr。
		 */
		char *ptr = page_address(bvec.bv_page) + bvec.bv_offset;
		len = bvec.bv_len; /* 当前内存段的字节长度 */

		/* 🔑 判断本次 bio 的 I/O 方向 */
		if(bio_data_dir(bio) == READ)	/* 读数据：从 RAMDisk 内存区读取到数据缓冲区 */
			memcpy(ptr, ramdisk.ramdiskbuf + offset, len);
		else if(bio_data_dir(bio) == WRITE)	/* 写数据：从数据缓冲区写入到 RAMDisk 内存区 */
			memcpy(ramdisk.ramdiskbuf + offset, ptr, len);
		
		/* 累加偏移量，使得下一个内存段写入/读取到连续的磁盘字节地址中 */
		offset += len;
	}
	
	/* 🔑 数据拷贝完成，向 bio 的标志位中设置 BIO_UPTODATE 标志，表示 I/O 处理成功 */
	set_bit(BIO_UPTODATE, &bio->bi_flags);
	
	/* 🔑 通知 bio 的发起者当前操作已完成。
	 *    第二个参数表示错误号，0 代表成功。 */
	bio_endio(bio, 0);
}

/*
 * @description	: 驱动入口函数
 * @param 		: 无
 * @return 		: 0 成功；其他 失败
 */
static int __init ramdisk_init(void)
{
	int ret = 0;
	printk("ramdisk init\r\n");

	/* 1、申请用于模拟块设备的内核内存 */
	ramdisk.ramdiskbuf = kzalloc(RAMDISK_SIZE, GFP_KERNEL);
	if(ramdisk.ramdiskbuf == NULL) {
		ret = -EINVAL;
		goto ram_fail;
	}

	/* 2、初始化自旋锁 */
	spin_lock_init(&ramdisk.lock);

	/* 3、注册块设备驱动（由系统自动动态分配主设备号） */
	ramdisk.major = register_blkdev(0, RAMDISK_NAME);
	if(ramdisk.major < 0) {
		goto register_blkdev_fail;
	}  
	printk("ramdisk major = %d\r\n", ramdisk.major);

	/* 4、分配并初始化 gendisk 结构，支持 3 个分区 */
	ramdisk.gendisk = alloc_disk(RADMISK_MINOR);
	if(!ramdisk.gendisk) {
		ret = -EINVAL;
		goto gendisk_alloc_fail;
	}

	/* 5、🔑 分配原始请求队列
	 *    由于我们要使用“制造请求”直接处理，不需要 I/O 调度层，
	 *    但块设备架构仍要求我们分配并持有一个 request_queue，所以使用 blk_alloc_queue() 仅仅分配基础的队列结构，
	 *    它不会开启 I/O 调度器。
	 */
	ramdisk.queue = blk_alloc_queue(GFP_KERNEL);
	if(!ramdisk.queue){
		ret = -EINVAL;
		goto blk_allo_fail;
	}

	/* 6、🔑 绑定“制造请求”函数
	 *    通过 blk_queue_make_request 将自定义的制造请求回调函数绑定到该队列。
	 *    这样，当文件系统发生读写时，内核会直接跳转至 ramdisk_make_request_fn 执行数据拷贝，
	 *    不再进行合并、排序等 I/O 调度计算。
	 */
	blk_queue_make_request(ramdisk.queue, ramdisk_make_request_fn);

	/* 7、添加(注册)disk */
	ramdisk.gendisk->major = ramdisk.major;		/* 主设备号 */
	ramdisk.gendisk->first_minor = 0;			/* 起始次设备号为 0 */
	ramdisk.gendisk->fops = &ramdisk_fops; 		/* 操作函数 */
	ramdisk.gendisk->private_data = &ramdisk;	/* 将私有数据指针指向我们的自定义结构体 */
	ramdisk.gendisk->queue = ramdisk.queue;		/* 🔑 绑定请求队列 */
	sprintf(ramdisk.gendisk->disk_name, RAMDISK_NAME); /* 设置设备名：/dev/ramdisk */
	
	/* set_capacity 设置磁盘设备容量，单位为 512 字节的扇区数 */
	set_capacity(ramdisk.gendisk, RAMDISK_SIZE/512);	
	
	/* 注册并添加该磁盘到内核 */
	add_disk(ramdisk.gendisk);

	return 0;

/* 错误处理：反向顺序释放资源，防止内存泄露 */
blk_allo_fail:
	put_disk(ramdisk.gendisk);
gendisk_alloc_fail:
	unregister_blkdev(ramdisk.major, RAMDISK_NAME);
register_blkdev_fail:
	kfree(ramdisk.ramdiskbuf); /* 释放内存 */
ram_fail:
	return ret;
}

/*
 * @description	: 驱动出口函数
 * @param 		: 无
 * @return 		: 无
 */
static void __exit ramdisk_exit(void)
{
	printk("ramdisk exit\r\n");
	
	/* 从系统中注销并删除 gendisk */
	del_gendisk(ramdisk.gendisk);
	put_disk(ramdisk.gendisk);

	/* 🔑 清理并销毁请求队列 */
	blk_cleanup_queue(ramdisk.queue);

	/* 注销块设备的主设备号 */
	unregister_blkdev(ramdisk.major, RAMDISK_NAME);

	/* 释放分配给 RAMDisk 的 2MB 物理空间 */
	kfree(ramdisk.ramdiskbuf); 
}

module_init(ramdisk_init);
module_exit(ramdisk_exit);
MODULE_LICENSE("GPL");
MODULE_AUTHOR("zuozhongkai");
