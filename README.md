# Linux 驱动学习笔记 -- by Google Antigravity

基于正点原子 I.MX6ULL 阿尔法开发板的 Linux 驱动例程学习笔记。

每个例程都添加了**详细的中文注释**，适合零基础初学者阅读学习。

## 目录结构

| 文件夹 | 内容 | 说明 |
|--------|------|------|
| 01_chrdevbase | 字符设备驱动基础框架 | 最基础的字符设备驱动骨架，使用旧式 register_chrdev API，演示内核/用户空间数据传递 |
| 02_led | LED 驱动（寄存器直操） | 直接操作 SoC 寄存器（ioremap + readl/writel）控制 GPIO，点亮 LED |
| 03_newchrled | 新字符设备驱动 | 引入现代字符设备注册 API (cdev) 并实现自动创建设备节点 (/dev/newchrled) |
| 04_dtsled | 设备树 LED 驱动 | 引入设备树描述硬件资源，通过 OF 函数与 of_iomap 映射硬件寄存器 |
| 05_gpioled | GPIO LED 驱动 | 基于设备树的 GPIO 子系统 LED 驱动 |
| 06_beep | 蜂鸣器驱动 | 基于设备树的 GPIO 子系统蜂鸣器驱动 |
| 07_atomic | 原子操作互斥驱动 | 使用原子变量 atomic_t 独占设备，防止多应用并发访问冲突 |
| 08_spinlock | 自旋锁互斥驱动 | 使用自旋锁 spinlock_t 保护临界区，实现设备互斥访问 |
| 09_semaphore | 信号量互斥驱动 | 使用信号量 semaphore 保护临界区，实现进程可中断阻塞独占设备 |
| 10_mutex | 互斥体互斥驱动 | 使用互斥体 mutex 保护临界区，实现进程可中断阻塞独占设备 |
| 11_key | 按键输入驱动 | 学习 GPIO 输入配置、引脚状态读取以及简单按键轮询检测 |
| 12_timer | 内核定时器驱动 | 学习内核软件定时器结构、HZ/jiffies 时间机制、ioctl 控制指令下发 |
| 13_irq | 中断及消抖驱动 | 学习硬件中断申请注册(request_irq)与释放，配合内核定时器实现中断消抖 |
| 14_blockio | 阻塞IO驱动 | 学习等待队列(wait_queue)实现阻塞IO，进程在无数据时休眠，有数据时被唤醒，对比非阻塞轮询效率优势 |
| 15_noblockio | 非阻塞IO驱动 | 学习 O_NONBLOCK 标志、poll/select 多路复用、驱动 .poll 接口实现、poll_wait 注册机制与 POLLIN 事件掩码 |
| 16_asyncnoti | 异步通知驱动 | 学习异步通知（fasync + SIGIO 信号）机制，包括应用层信号注册、文件属主设置、FASYNC标志启用，以及驱动层异步队列与信号发送 |
| 17_platform | Platform设备驱动 | 学习 Linux 平台总线（Platform Bus）模型，掌握设备资源（platform_device）与驱动逻辑（platform_driver）匹配与解耦机制，利用 platform_get_resource 获取资源 |
| 18_dtsplatform | 设备树Platform驱动 | 学习设备树环境下 Platform 驱动匹配机制（.of_match_table 兼容性字符串匹配），并结合 Linux GPIO 子系统 API 简化引脚申请与控制 |
| 19_miscbeep | MISC设备驱动 | 学习 Linux MISC 杂项设备驱动框架，使用 struct miscdevice 简化字符设备注册流程（共享主设备号 10 并自动创建设备节点） |
| 20_input | input子系统驱动 | 学习 Linux 输入子系统（Input Subsystem）框架，利用 struct input_dev 注册输入设备并配置键值，使用 input_report_key 和 input_sync 上报事件 |
| 21_iic | I2C设备驱动 | 学习 Linux I2C 总线子系统框架，注册 i2c_driver 驱动，掌握使用 i2c_transfer 与 i2c_msg 读写从机寄存器，实现 AP3216C 传感器数据采集 |
| 22_spi | SPI设备驱动 | 学习 Linux SPI 总线子系统框架，注册 spi_driver 驱动，利用 spi_transfer 与 spi_message 读写从机寄存器，采集并解析 ICM20608 六轴运动数据 |
| 23_multitouch | 多点电容触摸屏驱动 | 学习 Linux 多点触摸（MT Protocol B）协议与线程化中断，包含 FT5x06 和 GT9147 两种触摸芯片的驱动实现，掌握 input_mt_slot、input_mt_init_slots 等核心 API |
| 24_ramdisk_withrequest | 块设备驱动（请求队列） | 学习 Linux 块设备驱动框架，使用内存模拟磁盘（RAMDisk），掌握 gendisk、request_queue、block_device_operations 等核心结构，理解 I/O 调度与请求处理机制 |
| 25_ramdisk_norequest | 块设备驱动（无请求队列） | 学习块设备“制造请求”模式，绕过内核 I/O 调度器，直接遍历处理 bio 及其包含的 bio_vec 物理段，了解低延迟、随机读写设备（SSD/RAMDisk）的驱动优化机制 |
| 26_regmap | RegmapAPI驱动 | 学习 Linux Regmap (寄存器映射) 框架，掌握通过 regmap_config 规范接口读写位长与 SPI 读掩码(read_flag_mask)，使用 regmap_init_i2c/spi 统一 I2C(AP3216C) 与 SPI(ICM20608) 的寄存器读写 API，并使用 regmap_bulk_read 实现多字节高效连续读取 |
| 27_iio | IIO子系统驱动 | 学习 Linux IIO (工业 I/O) 子系统框架，掌握 struct iio_dev、iio_chan_spec 的配置，实现直接模式（INDIO_DIRECT_MODE）下的 sysfs 属性读取 (read_raw) 与写入 (write_raw)，并学习 triggered buffer 模式（ap3216c_temp.c）下的硬件中断触发、时间戳收集与数据推送机制 |
| 28_adc | 内置ADC测试 | 本实验无需单独编写驱动，使用 NXP 内置的 VF610 ADC 驱动，掌握如何在用户空间通过读取 IIO 框架导出的 sysfs 节点 `in_voltage_scale` 与 `in_voltage1_raw` 计算实际物理电压值 |





## 学习环境

- 开发板：正点原子 I.MX6ULL 阿尔法
- 内核版本：Linux 4.1.15
- 交叉编译器：arm-linux-gnueabihf-gcc

## 说明

- 所有代码均添加了详细的中文逐行注释
- 注释以初学者视角编写，尽可能解释每一个知识点
