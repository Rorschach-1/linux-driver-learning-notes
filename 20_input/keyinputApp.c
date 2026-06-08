/*
 * ============================================================================
 * 【keyinputApp.c —— Input 子系统测试应用程序】
 * ============================================================================
 *
 * 功能说明
 * ────────
 *   本应用配合 keyinput 驱动使用，演示如何读取并解析 Linux 输入子系统的标准事件包。
 *   在 Linux 驱动中，输入设备（键盘、鼠标、触摸屏、按键等）所产生的事件都由系统统一包装为
 *   标准的 `struct input_event` 数据包，并通过 `/dev/input/eventX` 输出到用户空间。
 *
 * `struct input_event` 结构体说明 (定义在 <linux/input.h> 中)
 * ──────────────────────────────────────────────────────────
 *   ```c
 *   struct input_event {
 *       struct timeval time; // 事件发生的时间戳
 *       __u16 type;          // 事件类型（如 EV_KEY、EV_REL、EV_ABS 等）
 *       __u16 code;          // 事件代码（如按键事件中的 KEY_0、KEY_ENTER，或坐标事件中的 X、Y 轴值）
 *       __s32 value;         // 事件值（按键事件中 1 代表按下，0 代表松开，2 代表长按连发）
 *   };
 *   ```
 *
 * 使用方法
 * ────────
 *   1. 编译 App：
 *      arm-linux-gnueabihf-gcc keyinputApp.c -o keyinputApp
 *   2. 加载内核模块：
 *      depmod
 *      modprobe keyinput.ko (加载驱动)
 *   3. 检查设备节点：
 *      查看 `/proc/bus/input/devices` 可以确认我们注册的 `keyinput` 设备所绑定的 event 节点号（例如 event1）。
 *   4. 运行测试：
 *      ./keyinputApp /dev/input/event1
 *   5. 按下 KEY0 按键，终端将循环打印：
 *      "key 11 press"   (11 代表 KEY_0，1 代表按下)
 *      "key 11 release" (11 代表 KEY_0，0 代表松开)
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
#include <linux/input.h> /* 🔑 必须引入此头文件以获取 struct input_event 和 EV_KEY 等事件常量 */

/* 声明一个 input_event 结构体变量，用于接收单次输入事件的信息 */
static struct input_event inputevent;

/*
 * @description		: main主程序
 * @param - argc 	: argv数组元素个数
 * @param - argv 	: 具体参数列表
 * @return 			: 0 成功; 其他 失败
 */
int main(int argc, char *argv[])
{
	int fd;
	int err = 0;
	char *filename;

	/* 校验参数 */
	if(argc != 2) {
		printf("Error Usage!\r\n");
		printf("Usage: %s <event_dev_path> (e.g. /dev/input/event1)\r\n", argv[0]);
		return -1;
	}

	filename = argv[1];

	/* 打开输入设备节点文件（例如 /dev/input/event1）
	 * 以可读写方式打开
	 */
	fd = open(filename, O_RDWR);
	if (fd < 0) {
		printf("Can't open file %s\r\n", filename);
		return -1;
	}

	/* 循环读取输入事件 */
	while (1) {
		/* 🔑 通过 read() 阻塞式读取事件数据
		 * 每次读取的大小必须是 `struct input_event` 的倍数。
		 * read() 在无数据输入时会挂起（由 evdev 机制管理），直到有按键事件发生。
		 */
		err = read(fd, &inputevent, sizeof(inputevent));
		if (err > 0) { /* 读取数据成功 */
			/* 🔑 解析事件类型 */
			switch (inputevent.type) {
				case EV_KEY: /* 按键或按钮事件 */
					if (inputevent.code < BTN_MISC) { /* 键盘类标准按键 (键值小于 256) */
						/* code：键值（如 11），value：1按下，0松开 */
						printf("key %d %s\r\n", inputevent.code, inputevent.value ? "press" : "release");
					} else { /* 摇杆、鼠标或自定义按键等 */
						printf("button %d %s\r\n", inputevent.code, inputevent.value ? "press" : "release");
					}
					break;

				/* 💡 其它可能需要处理的输入事件类型：
				 * case EV_REL: // 相对坐标（鼠标）
				 *     break;
				 * case EV_ABS: // 绝对坐标（触摸屏、重力传感器）
				 *     break;
				 * case EV_MSC: // 其它杂项事件
				 *     break;
				 * case EV_SW:  // 开关事件
				 *     break;
				 */
				default:
					break;
			}
		} else {
			printf("读取数据失败\r\n");
		}
	}
	
	close(fd);
	return 0;
}
