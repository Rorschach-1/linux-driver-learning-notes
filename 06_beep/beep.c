/*
 * ╔═══════════════════════════════════════════════════════════════════════════╗
 * ║                  Linux 字符设备驱动 —— 蜂鸣器 (BEEP)                      ║
 * ║                                                                         ║
 * ║  本文件是一个完整的 Linux 内核模块（Kernel Module），编译后生成 beep.ko。 ║
 * ║  它的作用是：让用户空间程序通过读写 /dev/beep 文件来控制蜂鸣器的开关。 ║
 * ╚═══════════════════════════════════════════════════════════════════════════╝
 *
 * ┌──────────────────────────────────────────────────────────────────────┐
 * │                     全局视角：代码执行顺序                            │
 * ├──────────────────────────────────────────────────────────────────────┤
 * │                                                                    │
 * │  虽然代码在文件中从上往下排列，但它们的 **执行顺序** 并不是从上往下的。 │
 * │  真正的执行顺序如下（带★号的是你需要重点关注的）：                     │
 * │                                                                    │
 * │  ★第 1 步：insmod beep.ko （加载模块）                              │
 * │     └─→ 内核调用 beep_init()                                       │
 * │         ├─ 1.1 从设备树中查找蜂鸣器的硬件信息                        │
 * │         ├─ 1.2 配置 GPIO（设为输出，默认关闭蜂鸣器）                  │
 * │         └─ 1.3 注册字符设备（让 /dev/beep 出现）                     │
 * │                                                                    │
 * │  ★第 2 步：用户程序 open("/dev/beep")                               │
 * │     └─→ 内核自动调用 beep_open()                                    │
 * │         └─ 把设备结构体存入文件私有数据                               │
 * │                                                                    │
 * │  ★第 3 步：用户程序 write(fd, &data, 1)                             │
 * │     └─→ 内核自动调用 beep_write()                                   │
 * │         └─ 根据写入的值控制 GPIO 电平，从而开/关蜂鸣器                │
 * │                                                                    │
 * │  ★第 4 步：用户程序 close(fd)                                       │
 * │     └─→ 内核自动调用 beep_release()                                 │
 * │         └─ 本驱动中无需特殊清理                                     │
 * │                                                                    │
 * │  ★第 5 步：rmmod beep （卸载模块）                                  │
 * │     └─→ 内核调用 beep_exit()                                       │
 * │         └─ 注销字符设备，/dev/beep 消失                              │
 * │                                                                    │
 * └──────────────────────────────────────────────────────────────────────┘
 *
 * ┌──────────────────────────────────────────────────────────────────────┐
 * │                    为什么代码不能按执行顺序排列？                      │
 * ├──────────────────────────────────────────────────────────────────────┤
 * │                                                                    │
 * │  在 C 语言中，函数必须 **先定义，后使用**。                           │
 * │                                                                    │
 * │  beep_init() 需要引用 beep_fops（文件操作表）                        │
 * │       ↑                                                            │
 * │  beep_fops 需要引用 beep_open, beep_write, beep_release             │
 * │       ↑                                                            │
 * │  所以这三个函数必须写在 beep_fops 之前                               │
 * │  beep_fops 必须写在 beep_init() 之前                                │
 * │                                                                    │
 * │  因此文件中的排列顺序是：                                            │
 * │  头文件 → 宏 → 结构体 → open/write/release → fops → init → exit    │
 * │                                                                    │
 * │  但实际执行顺序是：                                                  │
 * │  init → open → write → release → exit                              │
 * │                                                                    │
 * │  请在下面的注释中跟随"第X步"的标注来理解执行顺序。                    │
 * └──────────────────────────────────────────────────────────────────────┘
 */

/* =========================================================================
 *  【准备工作 A】头文件 —— 引入内核提供的工具
 * =========================================================================
 *
 *  写驱动就像搭积木，这些头文件就是"积木零件包"。
 *  每个头文件提供一组特定功能的函数和数据结构定义。
 *  没有它们，编译器不认识我们要用的内核 API。
 */
#include <linux/delay.h> /* 延时函数: mdelay(), udelay() 等                */
#include <linux/errno.h> /* 错误码: -EINVAL(无效参数), -EFAULT(地址错误) 等  */
#include <linux/gpio.h>  /* GPIO 子系统 API: gpio_direction_output,         */
#include <linux/ide.h>   /* 杂项定义（正点原子教程习惯包含）                  */
#include <linux/init.h>  /* module_init / module_exit 宏                   */
#include <linux/kernel.h> /* printk() —— 内核中的 printf，输出到 dmesg      */
#include <linux/module.h> /* MODULE_LICENSE 等模块信息声明宏                  */
#include <linux/types.h>  /* 内核基本数据类型: u8, u32, dev_t 等             */
                          /*                  gpio_set_value 等              */
#include <linux/cdev.h>   /* 字符设备框架: struct cdev, cdev_init, cdev_add  */
#include <linux/device.h> /* 自动创建设备节点: class_create, device_create   */
#include <linux/of.h>     /* 设备树操作: of_find_node_by_path 等             */
#include <linux/of_address.h> /* 设备树地址解析（本驱动未用到，保留兼容性）       */
#include <linux/of_gpio.h> /* ★ 核心：of_get_named_gpio()                    */
/*   从设备树节点中解析 GPIO 编号                   */
#include <asm/io.h>       /* I/O 操作 (readl/writel，本驱动未使用)            */
#include <asm/mach/map.h> /* ARM 平台内存映射                                */
#include <asm/uaccess.h>  /* copy_from_user —— 安全地从用户空间拷贝数据       */

/***************************************************************
Copyright © ALIENTEK Co., Ltd. 1998-2029. All rights reserved.
文件名		: beep.c
作者	  	: 左忠凯
版本	   	: V1.0
描述	   	: 蜂鸣器驱动程序。
其他	   	: 无
论坛 	   	: www.openedv.com
日志	   	: 初版V1.0 2019/7/15 左忠凯创建
***************************************************************/

/* =========================================================================
 *  【准备工作 B】宏定义 —— 给"魔法数字"取个名字
 * =========================================================================
 */
#define BEEP_CNT 1       /* 设备个数：只管理 1 个蜂鸣器设备                   */
#define BEEP_NAME "beep" /* 设备名称，最终会出现在 /dev/beep */
#define BEEPOFF 0        /* 关蜂鸣器的命令值 (用户写 0 → 关)                  */
#define BEEPON 1         /* 开蜂鸣器的命令值 (用户写 1 → 开)                  */

/* =========================================================================
 *  【准备工作 C】设备结构体 —— 本驱动所有信息的"大本营"
 * =========================================================================
 *
 *  为什么要定义一个结构体？
 *  ──────────────────────
 *  一个驱动需要维护很多信息：设备号、GPIO编号、设备节点指针……
 *  如果用一堆零散的全局变量来保存，代码会非常混乱。
 *  把它们全部打包到一个结构体里，管理起来清晰、统一。
 *
 *  这个结构体就像蜂鸣器设备的"身份证 + 户口本"，包含了：
 *  - 设备的身份信息（设备号 major/minor）
 *  - 设备在内核中的注册信息（cdev, class, device）
 *  - 设备的硬件连接信息（GPIO 编号，设备树节点）
 */
struct beep_dev {
  dev_t devid; /* 设备号 = 主设备号 << 20 | 次设备号              */
               /* 主设备号：标识驱动类型（如 204=蜂鸣器驱动）       */
               /* 次设备号：标识同一驱动下的不同设备（这里只有 0）   */

  struct cdev cdev; /* 字符设备结构体                                   */
                    /* 内核用它来表示"这是一个字符设备"                  */
                    /* 它内部存储了 file_operations 指针和设备号        */

  struct class *class; /* 设备类指针                                      */
                       /* 在 /sys/class/ 下创建目录，                      */
                       /* 供 udev/mdev 自动创建 /dev 设备文件              */

  struct device *device; /* 设备指针                                        */
                         /* 在 /sys/class/beep/ 下创建设备信息               */

  int major; /* 主设备号（从 devid 中提取）                      */
  int minor; /* 次设备号（从 devid 中提取）                      */

  struct device_node *nd; /* 设备树节点指针                                   */
                          /* 指向设备树中 /beep 这个节点的内存表示            */
  /* 通过它可以读取该节点下的所有属性                  */

  int beep_gpio; /* GPIO 编号                                       */
                 /* 这是 Linux GPIO 子系统分配的全局编号              */
                 /* 通过这个编号就能控制蜂鸣器引脚的电平              */
};

/*
 * 创建一个全局的设备结构体实例。
 *
 * 因为这是全局变量，编译器会自动把所有成员初始化为 0/NULL。
 * 其中 major = 0 很重要，后面 init 函数会据此判断走"动态分配设备号"的路径。
 *
 * 【注意】实际生产项目中，如果要支持多个蜂鸣器，应该改成动态分配，
 * 不用全局变量。但作为学习示例，用全局变量更简单直观。
 */
struct beep_dev beep;

/* =========================================================================
 *  ┌────────────────────────────────────────────────────────────────────┐
 *  │  ★★★ 第 2 步 ★★★                                                 │
 *  │  用户程序调用 open("/dev/beep") 时，内核自动调用此函数             │
 *  └────────────────────────────────────────────────────────────────────┘
 * =========================================================================
 *
 *  调用链：
 *  ─────────────────────────────────────────────────────────
 *  用户空间                          内核空间
 *  ─────────────────────────────────────────────────────────
 *  fd = open("/dev/beep", O_RDWR)
 *       │
 *       ├─→ 系统调用 sys_open()
 *       │     │
 *       │     ├─→ 根据路径 "/dev/beep" 找到文件的 inode
 *       │     │   （inode 是内核中代表一个文件的数据结构，
 *       │     │    它记录了文件的设备号、大小、权限等元信息。
 *       │     │    对于设备文件，inode 里记录了主/次设备号。）
 *       │     │
 *       │     ├─→ 根据 inode 中的设备号，在 cdev_map 中找到 beep.cdev
 *       │     │   （cdev_map 是内核维护的一张全局哈希表，
 *       │     │    key=设备号，value=对应的 cdev 结构体指针。
 *       │     │    第 1 步中的 cdev_add() 就是往这个表里插入记录。）
 *       │     │
 *       │     ├─→ 从 beep.cdev 中取出 file_operations 指针 → beep_fops
 *       │     │   （cdev_init() 时绑定的）
 *       │     │
 *       │     └─→ 调用 beep_fops.open(inode, filp) → 即 beep_open()
 *       │
 *       └─→ 得到文件描述符 fd (例如 fd=3)
 *  ─────────────────────────────────────────────────────────
 *
 *  参数说明：
 *  @inode ：本驱动中没有用到这个参数。
 *           它是内核传入的，代表 /dev/beep 这个文件的 inode。
 *           高级驱动中，如果一个驱动管理多个设备，可以通过
 *           inode->i_cdev 和 container_of() 来找到对应的设备结构体。
 *           但本驱动只有一个全局的 beep 结构体，直接引用即可。
 *
 *  @filp  ：代表用户打开的这个文件实例（每次 open 都会创建一个新的 filp）。
 *           filp->private_data 是一个 void* 指针，我们可以把自己的
 *           数据挂上去，后续的 write/release 函数都能通过 filp 再拿回来。
 *
 *  函数体只做了一件事：把设备结构体 beep 的地址存入 filp->private_data。
 *  这样后续 write/release 就能通过 filp->private_data 拿到设备信息，
 *  而不需要依赖全局变量名。这是 Linux 驱动的标准编程习惯。
 */
static int beep_open(struct inode *inode, struct file *filp) {
  filp->private_data = &beep;
  return 0;
}

/* =========================================================================
 *  ┌────────────────────────────────────────────────────────────────────┐
 *  │  ★★★ 第 3 步 ★★★                                                 │
 *  │  用户程序调用 write(fd, &data, 1) 时，内核自动调用此函数          │
 *  └────────────────────────────────────────────────────────────────────┘
 * =========================================================================
 *
 *  调用链：
 *  ─────────────────────────────────────────────────────────
 *  用户空间                          内核空间
 *  ─────────────────────────────────────────────────────────
 *  write(fd, &databuf, 1)
 *       │
 *       ├─→ 系统调用 sys_write()
 *       │     │
 *       │     ├─→ 根据 fd 找到 filp (文件实例)
 *       │     │   （fd 就是一个数组下标，filp = 进程的文件表[fd]）
 *       │     │
 *       │     └─→ 调用 filp->f_op->write(filp, buf, cnt, offt)
 *       │         → 即 beep_write()
 *       │
 *       └─→ 得到写入的字节数（或错误码）
 *  ─────────────────────────────────────────────────────────
 *
 *  【核心原理：用户空间 vs 内核空间的数据传递】
 *
 *  用户程序的 buf 指针指向的是 **用户空间** 的内存。
 *  内核代码不能直接用普通指针去读用户空间的内存（会触发安全异常）。
 *  必须使用 copy_from_user() 来安全地拷贝数据：
 *    - 它会检查用户指针是否合法
 *    - 它会处理缺页异常
 *    - 它返回"未成功拷贝的字节数"（0 = 全部成功）
 *
 *  【硬件控制原理：GPIO 控制蜂鸣器】
 *
 *  蜂鸣器的电路连接：
 *    SoC 的 GPIO5_IO01 引脚 → 三极管 → 蜂鸣器 → GND
 *
 *  蜂鸣器是低电平有效（active-low）：
 *    gpio_set_value(gpio, 0) → 输出低电平 → 三极管导通 → 蜂鸣器响
 *    gpio_set_value(gpio, 1) → 输出高电平 → 三极管截止 → 蜂鸣器停
 *
 *  所以用户写 1 (BEEPON) 时，GPIO 输出 0（低电平），是反过来的。
 */
static ssize_t beep_write(struct file *filp, const char __user *buf, size_t cnt,
                          loff_t *offt) {
  int retvalue;
  unsigned char databuf[1]; /* 内核空间的接收缓冲区（只需 1 字节） */
  unsigned char beepstat;
  struct beep_dev *dev = filp->private_data; /* 取回第 2 步存入的设备结构体 */

  /* 从用户空间安全地拷贝 1 字节数据到内核的 databuf 中 */
  retvalue = copy_from_user(databuf, buf, cnt);
  if (retvalue < 0) {
    printk("kernel write failed!\r\n");
    return -EFAULT;
  }

  beepstat = databuf[0]; /* 取出用户传入的命令：0=关, 1=开 */

  if (beepstat == BEEPON) {
    gpio_set_value(dev->beep_gpio, 0); /* 输出低电平 → 蜂鸣器响 */
  } else if (beepstat == BEEPOFF) {
    gpio_set_value(dev->beep_gpio, 1); /* 输出高电平 → 蜂鸣器停 */
  }
  return 0;
}

/* =========================================================================
 *  ┌────────────────────────────────────────────────────────────────────┐
 *  │  ★★★ 第 4 步 ★★★                                                 │
 *  │  用户程序调用 close(fd) 时，内核自动调用此函数                     │
 *  └────────────────────────────────────────────────────────────────────┘
 * =========================================================================
 *
 *  close() 时内核会：
 *    1. 将 beep 模块的引用计数 -1（对应 open 时的 +1）
 *    2. 调用 beep_fops.release，即本函数
 *
 *  本驱动很简单，release 中不需要做任何清理工作（GPIO 在模块卸载时才释放）。
 *  但函数签名必须符合内核要求，不能省略。
 */
static int beep_release(struct inode *inode, struct file *filp) { return 0; }

/* =========================================================================
 *  【准备工作 D】文件操作表 (file_operations) —— 连接用户调用和驱动函数的"桥梁"
 * =========================================================================
 *
 *  【这是什么？】
 *  file_operations 是一个内核定义的结构体，里面全是函数指针。
 *  它就像一张"对照表"，告诉内核：
 *      "当用户对 /dev/beep 做某个操作时，请调用我的哪个函数"
 *
 *  对照关系：
 *  ┌──────────────────────┬──────────────────┬───────────────────────┐
 *  │   用户空间调用        │   fops 成员       │   驱动实现             │
 *  ├──────────────────────┼──────────────────┼───────────────────────┤
 *  │   open("/dev/beep")  │   .open          │   beep_open()         │
 *  │   write(fd, ...)     │   .write         │   beep_write()        │
 *  │   close(fd)          │   .release       │   beep_release()      │
 *  │   read(fd, ...)      │   .read          │   （未注册，不支持）    │
 *  └──────────────────────┴──────────────────┴───────────────────────┘
 *
 *  【.owner = THIS_MODULE 的作用】
 *  THIS_MODULE 指向当前模块（beep.ko）的管理结构体。
 *  内核用它来做"引用计数"：
 *    - 有人 open 设备时，模块引用计数 +1
 *    - 有人 close 设备时，模块引用计数 -1
 *    - rmmod 时，如果引用计数 > 0，内核拒绝卸载（防止崩溃）
 *  如果不设置 .owner，用户正在使用设备时 rmmod 能成功，
 *  内核会访问已释放的代码内存 → Kernel Panic。
 */
static struct file_operations beep_fops = {
    .owner = THIS_MODULE,
    .open = beep_open,
    .write = beep_write,
    .release = beep_release,
};

/* =========================================================================
 *  ┌────────────────────────────────────────────────────────────────────┐
 *  │  ★★★ 第 1 步 ★★★                                                 │
 *  │  insmod beep.ko 时，内核自动调用此函数（整个驱动的入口）           │
 *  └────────────────────────────────────────────────────────────────────┘
 * =========================================================================
 *
 *  当你在终端执行 insmod beep.ko 时：
 *    1. 内核把 beep.ko 的代码加载到内核内存中
 *    2. 创建一个 struct module 来管理这个模块
 *    3. 调用 module_init() 指定的函数 → beep_init()
 *
 *  beep_init() 完成两大任务：
 *    任务一：从设备树获取硬件信息，配置 GPIO
 *    任务二：向内核注册字符设备，让 /dev/beep 出现
 */
static int __init beep_init(void) {
  int ret = 0;

  /* ===================================================================
   *  任务一：从设备树获取硬件信息，配置 GPIO
   * ===================================================================
   *
   *  【什么是设备树？为什么需要它？】
   *
   *  设备树 (Device Tree) 是一个描述硬件的数据文件（.dts），
   *  它独立于驱动代码，告诉内核"板子上有哪些硬件、连接在哪些引脚"。
   *
   *  没有设备树的时代，硬件信息是写死在驱动代码里的，换一块板子就要改代码。
   *  有了设备树，驱动代码只写"怎么控制"，"控制哪个引脚"的信息写在设备树里。
   *  换板子只需要改设备树，驱动代码不用动。
   *
   *  设备树在系统启动时被 U-Boot 加载到内存，内核启动后会解析它，
   *  把所有节点/属性组织成一棵内存中的树形结构。
   *  驱动可以用 of_xxx() 系列函数来查询这棵树。
   */

  /* ─── 步骤 1.1：在设备树中查找蜂鸣器节点 ─── */
  /*
   *  设备树中有如下节点（在 .dts 文件中定义）：
   *
   *    / {                              // 根节点
   *        beep {                       // 蜂鸣器节点
   *            compatible = "atkalpha-beep";
   *            pinctrl-names = "default";
   *            pinctrl-0 = <&pinctrl_beep>;
   *            beep-gpio = <&gpio5 1 GPIO_ACTIVE_LOW>;
   *            status = "okay";
   *        };
   *    };
   *
   *  of_find_node_by_path("/beep") 的作用：
   *    - 在内核解析好的设备树中，按路径 "/beep" 查找节点
   *    - 找到则返回 device_node 指针（代表这个节点的内存结构）
   *    - 找不到返回 NULL
   *
   *  找到节点后，就能通过这个指针读取该节点下的所有属性。
   */
  beep.nd = of_find_node_by_path("/beep");
  if (beep.nd == NULL) {
    printk("beep node not find!\r\n");
    return -EINVAL; /* 返回 -EINVAL（无效参数），模块加载失败 */
  } else {
    printk("beep node find!\r\n");
  }

  /* ─── 步骤 1.2：从设备树节点中解析 GPIO 编号 ─── */
  /*
   *  设备树中 beep 节点的 GPIO 属性：
   *    beep-gpio = <&gpio5 1 GPIO_ACTIVE_LOW>;
   *                 ─────  ─ ───────────────
   *                   │    │       │
   *                   │    │       └─ 标志：低电平有效
   *                   │    └──────── IO 序号：第 1 号引脚
   *                   └───────────── GPIO 控制器：gpio5
   *
   *  of_get_named_gpio(节点, "属性名", 索引) 的作用：
   *    - 在 beep.nd 节点中查找名为 "beep-gpio" 的属性
   *    - 索引 0 表示取第 0 个 GPIO（这个属性只定义了 1 个 GPIO）
   *    - 解析 <&gpio5 1 ...>，计算出 Linux GPIO 子系统中的全局编号
   *      （例如 gpio5 的基地址是 128，+ 引脚号 1 = 全局编号 129）
   *    - 返回这个全局编号，后续用这个编号就能控制引脚
   */
  beep.beep_gpio = of_get_named_gpio(beep.nd, "beep-gpio", 0);
  if (beep.beep_gpio < 0) {
    printk("can't get beep-gpio");
    return -EINVAL;
  }
  printk("beep-gpio num = %d\r\n", beep.beep_gpio);

  /* ─── 步骤 1.3：配置 GPIO 方向和初始电平 ─── */
  /*
   *  gpio_direction_output(编号, 初始值) 的作用：
   *    1. 设置该 GPIO 引脚的方向为"输出"
   *    2. 设置初始输出电平（1 = 高电平）
   *
   *  这里设为高电平，蜂鸣器是低电平才响，所以初始状态 = 蜂鸣器关闭。
   *
   *  【底层发生了什么？】
   *  GPIO 子系统会帮我们操作 SoC 的硬件寄存器：
   *    - GPIO 方向寄存器 (GPIOx_GDIR)：对应位设为 1（输出模式）
   *    - GPIO 数据寄存器 (GPIOx_DR)：对应位设为 1（高电平）
   *  而引脚的复用配置（把引脚功能设为 GPIO 模式）和电气属性（上下拉等）
   *  已经由 pinctrl 子系统根据设备树的 pinctrl-0 属性自动完成了。
   */
  ret = gpio_direction_output(beep.beep_gpio, 1);
  if (ret < 0) {
    printk("can't set gpio!\r\n");
  }

  /* ===================================================================
   *  任务二：向内核注册字符设备
   * ===================================================================
   *
   *  【字符设备注册的意义】
   *  完成 GPIO 配置后，硬件已经准备好了。但用户程序还无法访问蜂鸣器，
   *  因为用户程序必须通过 /dev 下的设备文件来和驱动通信。
   *
   *  注册字符设备的过程就是在告诉内核：
   *    "我是一个字符设备驱动，我的设备号是 XXX，
   *     当用户操作 /dev/beep 时，请调用我的这些函数（beep_fops）"
   *
   *  整个注册分 4 小步，每一步都缺一不可：
   */

  /* ─── 步骤 1.4：申请设备号 ─── */
  /*
   *  设备号是设备的"身份证号"，由主设备号 + 次设备号组成。
   *  主设备号标识驱动类型，次设备号标识同驱动下的不同设备。
   *
   *  因为 beep 是全局变量，major 初始化为 0，所以这里走 else 分支，
   *  使用 alloc_chrdev_region() 让内核动态分配一个空闲的设备号。
   *  这比手动指定更安全，不会和已有驱动冲突。
   */
  if (beep.major) { /* 如果已经预设了主设备号（非 0），就用指定的 */
    beep.devid = MKDEV(beep.major, 0);
    register_chrdev_region(beep.devid, BEEP_CNT, BEEP_NAME);
  } else { /* major = 0，让内核自动分配（推荐方式） */
    alloc_chrdev_region(&beep.devid, 0, BEEP_CNT, BEEP_NAME);
    beep.major = MAJOR(beep.devid); /* 从分配到的设备号中提取主设备号 */
    beep.minor = MINOR(beep.devid); /* 从分配到的设备号中提取次设备号 */
  }
  printk("beep major=%d,minor=%d\r\n", beep.major, beep.minor);

  /* ─── 步骤 1.5：初始化并注册 cdev ─── */
  /*
   *  cdev (char device) 是内核中"字符设备"的核心数据结构。
   *  它把 **设备号** 和 **file_operations** 关联在一起。
   *
   *  cdev_init()：初始化 cdev，并绑定 beep_fops
   *    → 之后内核就知道：beep.cdev 的操作函数集 = beep_fops
   *
   *  cdev_add()：把 cdev 注册到内核的 cdev_map 哈希表中
   *    → 之后内核就能通过设备号找到 beep.cdev，进而找到 beep_fops
   *
   *  这一步完成后，设备号 → cdev → file_operations 的关联就建立了。
   *  但 /dev/beep 文件还没有创建，用户程序还不能 open。
   */
  beep.cdev.owner = THIS_MODULE;
  cdev_init(&beep.cdev, &beep_fops);
  cdev_add(&beep.cdev, beep.devid, BEEP_CNT);

  /* ─── 步骤 1.6：创建设备类和设备节点 ─── */
  /*
   *  这两步的目的是让 /dev/beep 设备文件自动出现。
   *
   *  在 Linux 中，/dev 下的文件可以手动创建（mknod），
   *  但更方便的方式是让内核通知 udev/mdev 守护进程自动创建。
   *
   *  class_create()：
   *    → 在 /sys/class/ 下创建 "beep" 目录
   *    → /sys/class/beep/
   *
   *  device_create()：
   *    → 在 /sys/class/beep/ 下创建设备信息文件
   *    → /sys/class/beep/beep/dev 文件中写入 "主设备号:次设备号"
   *    → udev/mdev 检测到新设备信息后，自动执行 mknod /dev/beep
   *    → 于是 /dev/beep 就出现了！
   *
   *  到这里，用户程序终于可以 open("/dev/beep") 了。
   */
  beep.class = class_create(THIS_MODULE, BEEP_NAME);
  if (IS_ERR(beep.class)) {
    return PTR_ERR(beep.class);
  }

  beep.device = device_create(beep.class, NULL, beep.devid, NULL, BEEP_NAME);
  if (IS_ERR(beep.device)) {
    return PTR_ERR(beep.device);
  }

  return 0;
}

/* =========================================================================
 *  ┌────────────────────────────────────────────────────────────────────┐
 *  │  ★★★ 第 5 步 ★★★                                                 │
 *  │  rmmod beep 时，内核自动调用此函数（清理资源）                     │
 *  └────────────────────────────────────────────────────────────────────┘
 * =========================================================================
 *
 *  当你在终端执行 rmmod beep 时：
 *    1. 内核检查模块引用计数，如果 > 0（有人正在使用），拒绝卸载
 *    2. 引用计数 = 0，调用 module_exit() 指定的函数 → beep_exit()
 *    3. beep_exit() 返回后，内核释放模块占用的内存
 *
 *  清理原则：**按照创建的逆序来销毁**（像剥洋葱一样，先创建的后销毁）
 *
 *  创建顺序：设备号 → cdev → class → device
 *  销毁顺序：device → class → cdev → 设备号（反过来）
 *
 *  这是为了避免"先销毁底层，上层还在引用"导致空指针崩溃。
 */
static void __exit beep_exit(void) {
  /* 1. 从内核注销 cdev，设备号与 fops 的关联断开 */
  cdev_del(&beep.cdev);

  /* 2. 注销设备号，归还给内核 */
  unregister_chrdev_region(beep.devid, BEEP_CNT);

  /* 3. 销毁设备 → /dev/beep 消失 */
  device_destroy(beep.class, beep.devid);

  /* 4. 销毁设备类 → /sys/class/beep 目录消失 */
  class_destroy(beep.class);
}

/* =========================================================================
 *  【准备工作 E】模块信息声明 —— 告诉内核"入口在哪、出口在哪"
 * =========================================================================
 *
 *  module_init(beep_init)：
 *    告诉内核"加载本模块时请调用 beep_init 函数"
 *    内核把 beep_init 的地址记录在模块的 .init 段中
 *    insmod 时内核读取这个段，找到入口函数并调用
 *
 *  module_exit(beep_exit)：
 *    告诉内核"卸载本模块时请调用 beep_exit 函数"
 *    rmmod 时内核调用它来清理资源
 *
 *  MODULE_LICENSE("GPL")：
 *    声明模块遵循 GPL 开源协议。
 *    这不是可选的！很多内核符号（函数）只对 GPL 模块导出，
 *    如果不声明 GPL，编译或加载时可能会报错。
 *
 *  MODULE_AUTHOR：声明模块作者，可通过 modinfo beep.ko 查看。
 */
module_init(beep_init);
module_exit(beep_exit);
MODULE_LICENSE("GPL");
MODULE_AUTHOR("zuozhongkai");
