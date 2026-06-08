/*
 * ============================================================================
 * 【ap3216cApp.c —— AP3216C 传感器测试应用程序】
 * ============================================================================
 *
 * 功能说明
 * ────────
 *   本应用读取 `/dev/ap3216c` 字符设备节点，定时获取并打印 AP3216C 传感器的环境光强（ALS）、
 *   接近距离（PS）以及红外强度（IR）原始值。
 *
 * ⚠️ 返回值逻辑说明
 * ────────────────
 *   本 App 在 `read()` 之后做出了 `if (ret == 0)` 的成功判定。
 *   这是专门为匹配 `ap3216c.c` 驱动的硬编码 `return 0` 而设计的（正常 Linux 驱动成功时返回读取字节数）。
 *   初学者请着重理解该匹配关系。
 *
 * 使用方法
 * ────────
 *   1. 编译 App：
 *      arm-linux-gnueabihf-gcc ap3216cApp.c -o ap3216cApp
 *   2. 加载驱动：
 *      depmod
 *      modprobe ap3216c.ko (加载驱动，匹配成功后生成设备节点)
 *   3. 运行测试：
 *      ./ap3216cApp /dev/ap3216c
 *   4. 控制台将每 200ms 打印一次数据信息：
 *      "ir = 35, als = 120, ps = 5"
 *
 * ============================================================================
 */

#include "stdio.h"
#include "unistd.h"
#include "sys/types.h"
#include "sys/stat.h"
#include "sys/ioctl.h"
#include "fcntl.h"
#include "stdlib.h"
#include "string.h"
#include <poll.h>
#include <sys/select.h>
#include <sys/time.h>
#include <signal.h>
#include <fcntl.h>

/***************************************************************
Copyright © ALIENTEK Co., Ltd. 1998-2029. All rights reserved.
文件名		: ap3216cApp.c
作者	  	: 左忠凯
版本	   	: V1.0
描述	   	: ap3216c 设备测试 APP。
其他	   	: 无
使用方法	：./ap3216cApp /dev/ap3216c
论坛 	   	: www.openedv.com
日志	   	: 初版V1.0 2019/9/20 左忠凯创建
***************************************************************/

/*
 * @description		: main主程序
 * @param - argc 	: argv 数组元素个数
 * @param - argv 	: 参数列表
 * @return 			: 0 成功; 其他 失败
 */
int main(int argc, char *argv[])
{
	int fd;
	char *filename;
	unsigned short databuf[3];	/* 接收传感器数据的缓冲区 (包含 3 个 unsigned short，共 6 字节) */
	unsigned short ir, als, ps;
	int ret = 0;

	/* 参数数量检查 */
	if (argc != 2) {
		printf("Error Usage!\r\n");
		printf("Usage: %s <dev_path> (e.g. /dev/ap3216c)\r\n", argv[0]);
		return -1;
	}

	filename = argv[1];
	
	/* 打开传感器字符设备 */
	fd = open(filename, O_RDWR);
	if(fd < 0) {
		printf("can't open file %s\r\n", filename);
		return -1;
	}

	/* 循环读取传感器数值 */
	while (1) {
		/* 🔑 通过 read() 向驱动发起数据获取请求
		 *   - 第一个参数：设备文件描述符
		 *   - 第二个参数：缓冲区首地址，驱动将把数据写入此处
		 *   - 第三个参数：期望读取的长度（6 字节）
		 */
		ret = read(fd, databuf, sizeof(databuf));
		
		/* 🔑 检查返回值是否为 0 (代表读取成功) */
		if(ret == 0) { 			
			ir =  databuf[0]; 	/* 💡 提取红外强度 (IR) */
			als = databuf[1]; 	/* 💡 提取环境光强度 (ALS) */
			ps =  databuf[2]; 	/* 💡 提取物体接近度 (PS) */
			
			printf("ir = %d, als = %d, ps = %d\r\n", ir, als, ps);
		} else {
			printf("Read data failed or returned non-zero!\r\n");
		}
		
		/* 🔑 延时 200ms，以满足传感器转换周期和日常显示要求 */
		usleep(200000); 
	}
	
	close(fd);	/* 关闭文件描述符 */	
	return 0;
}
