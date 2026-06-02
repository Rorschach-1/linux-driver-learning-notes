# ═══════════════════════════════════════════════════════════════════════════
#  Linux 内核模块 Makefile —— chrdevbase 驱动的编译脚本
# ═══════════════════════════════════════════════════════════════════════════
#
#  【为什么不能用普通的 gcc 编译？】
#  驱动是内核的一部分，运行在内核空间。编译驱动需要：
#    1. 使用交叉编译器（ARM 开发板的 CPU 和你电脑的 CPU 架构不同）
#    2. 依赖内核源码的头文件和 Kbuild 系统
#    3. 最终产物是 .ko 文件（内核模块），不是普通的可执行文件
#
#  这个 Makefile 的核心思路是：
#    "去内核源码目录，用内核的编译系统来编译我的驱动"
#
#  【编译方法】
#  在本目录下执行 make 即可编译，生成 chrdevbase.ko
#
#  【用户程序 chrdevbaseApp 的编译】
#  用户程序不需要这个 Makefile，直接用交叉编译器即可：
#    arm-linux-gnueabihf-gcc chrdevbaseApp.c -o chrdevbaseApp
# ═══════════════════════════════════════════════════════════════════════════

# ─── 变量定义 ───

# KERNELDIR：内核源码目录的路径
# 编译驱动模块必须指定内核源码的位置，因为：
#   1. 驱动要用内核的头文件（如 <linux/module.h>）
#   2. 驱动要用内核的 Kbuild 编译框架
#   3. 编译出的 .ko 必须和运行的内核版本匹配
#
# 【注意】这个路径需要根据你的环境修改！
# 如果你用的是虚拟机 Ubuntu 编译，路径通常是你的内核源码解压位置。
KERNELDIR := /home/zuozhongkai/linux/IMX6ULL/linux/temp/linux-imx-rel_imx_4.1.15_2.1.0_ga_alientek

# CURRENT_PATH：当前目录（也就是 chrdevbase.c 所在的目录）
# $(shell pwd) 会执行 shell 命令 pwd，返回当前工作目录的绝对路径
CURRENT_PATH := $(shell pwd)

# obj-m：告诉内核 Kbuild 系统："请把 chrdevbase.c 编译为内核模块"
# obj-m 表示编译为可加载模块（.ko 文件）
# 如果写成 obj-y，则会直接编译进内核镜像（不需要 insmod）
# := chrdevbase.o 表示源文件是 chrdevbase.c（.o 是中间产物，Kbuild 自动找同名 .c）
obj-m := chrdevbase.o

# ─── 编译目标 ───

# build 是默认目标（make 不带参数时执行）
# 它依赖 kernel_modules 目标
build: kernel_modules

# kernel_modules：真正的编译命令
# $(MAKE) 就是 make 命令本身
# -C $(KERNELDIR)：进入内核源码目录
# M=$(CURRENT_PATH)：告诉内核 Kbuild "要编译的模块源码在这个目录"
# modules：Kbuild 的编译目标，表示"编译外部模块"
#
# 整个过程：
#   1. make 进入内核源码目录
#   2. 内核的 Kbuild 系统接管编译
#   3. 根据 obj-m 变量找到 chrdevbase.c
#   4. 用内核的编译规则和交叉编译器编译它
#   5. 生成 chrdevbase.ko（可加载内核模块文件）
kernel_modules:
	$(MAKE) -C $(KERNELDIR) M=$(CURRENT_PATH) modules

# clean：清除编译生成的中间文件和 .ko 文件
# 编译会生成很多中间文件：.o, .cmd, .mod.c, .order, .symvers 等
# make clean 可以一键清除，只保留源码
clean:
	$(MAKE) -C $(KERNELDIR) M=$(CURRENT_PATH) clean