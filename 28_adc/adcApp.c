/*
 * ============================================================================
 * 【28_adc/adcApp.c —— Linux 内置 ADC（VF610 ADC）的 IIO 框架应用测试】
 * ============================================================================
 *
 * 一、I.MX6ULL 内部 ADC 驱动背景
 * ──────────────────────────────────────
 *   I.MX6ULL 芯片自带了 2 个 12 位的模拟数字转换器 (ADC1 和 ADC2)。
 *   在正点原子的 Linux 发行版中，半导体厂商 NXP 官方已经提供了内部 ADC 的驱动程序，
 *   其实现文件位于 Linux 内核源码的 `drivers/iio/adc/vf610_adc.c`。
 *   因此，本实验不需要编写单独的内核驱动，直接配置设备树启用该 ADC 后，
 *   内核会自动将其注册到 IIO 子系统，并为我们在 sysfs 文件系统中建立对应的通道节点。
 *
 * 二、VF610 ADC 导出的 sysfs 节点说明
 * ──────────────────────────────────────
 *   ADC 会在 `/sys/bus/iio/devices/iio:device0/` 目录下生成以下节点：
 *   1) 🔑 `in_voltage_scale`
 *      - 读取该文件获取 ADC 通道公用的量程比例因子值 (Vref / 2^12)。
 *      - 例如参考电压 Vref = 3.3V (3300mV) 时，12 位 ADC 的分辨率为 3300 / 4096 ≈ 0.805664 mV/LSB。
 *   2) 🔑 `in_voltage1_raw`
 *      - 代表通道 1 (GPIO1_IO01) 上读到的 12 位原始 ADC 数字量 (范围 0~4095)。
 *
 * 三、应用层实际电压换算公式
 * ──────────────────────────────────────
 *   实际电压值 (V) = (scale * raw) / 1000
 *   - 其中 scale 代表每 LSB 所对应的毫伏数。
 *   - 两者相乘即为毫伏 (mV)，除以 1000 即可转换为标准的伏特 (V)。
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
#include <errno.h>

/* 🔑 辅助宏：读取指定的文件内容，并将读取到的浮点小数字符串转换为 float 类型数值保存 */
#define SENSOR_FLOAT_DATA_GET(ret, index, str, member)\
	ret = file_data_read(file_path[index], str);\
	dev->member = atof(str);\
	
/* 🔑 辅助宏：读取指定的文件内容，并将读取到的整数字符串转换为 int 类型数值保存 */
#define SENSOR_INT_DATA_GET(ret, index, str, member)\
	ret = file_data_read(file_path[index], str);\
	dev->member = atoi(str);\


/* 🔑 对应 VF610 内置 ADC1 通道 1 暴露在 IIO 系统下的绝对 sysfs 属性路径 */
static char *file_path[] = {
	"/sys/bus/iio/devices/iio:device0/in_voltage_scale",	/* 量程比率系数 */
	"/sys/bus/iio/devices/iio:device0/in_voltage1_raw",		/* 通道 1 原始数值 */
};

/* 文件路径数组对应的索引枚举 */
enum path_index {
	IN_VOLTAGE_SCALE = 0,
	IN_VOLTAGE_RAW,
};

/*
 * ADC 设备数据管理结构体
 */
struct adc_dev{
	int raw;		/* 12 位 ADC 原始数字量 (0~4095) */
	float scale;	/* 量程缩放因子 (mV/LSB) */
	float act;		/* 转换后的实际物理电压值 (V) */
};

struct adc_dev imx6ulladc;

/*
 * @description			: 读取指定的 sysfs 属性文件内容 (只读单次打开读取并关闭)
 * @param - filename 	: 要读取的文件路径
 * @param - str 		: 用于保存读取出文本的缓冲区
 * @return 				: 0 成功; 其他 失败
 */
static int file_data_read(char *filename, char *str)
{
	int ret = 0;
	FILE *data_stream;

	data_stream = fopen(filename, "r"); /* 以只读方式打开文件 */
	if(data_stream == NULL) {
		printf("can't open file %s\r\n", filename);
		return -1;
	}

	ret = fscanf(data_stream, "%s", str); /* 从数据流中提取第一段非空格字符串 */
	if(!ret) {
		printf("file read error!\r\n");
	} else if(ret == EOF) {
		/* 读到文件末尾的话，重置指针到文件头，以便下一次重新读取 */
		fseek(data_stream, 0, SEEK_SET);  
	}
	fclose(data_stream);	/* 关闭文件流，防止文件描述符泄露 */	
	return 0;
}

/*
 * @description	: 获取并计算 ADC 实际电压数据
 * @param - dev : 设备数据管理结构体指针
 * @return 		: 0 成功; 其他 失败
 */
static int adc_read(struct adc_dev *dev)
{
	int ret = 0;
	char str[50];

	/* 通过宏调用读取 scale 因子与原始 raw 数值 */
	SENSOR_FLOAT_DATA_GET(ret, IN_VOLTAGE_SCALE, str, scale);
	SENSOR_INT_DATA_GET(ret, IN_VOLTAGE_RAW, str, raw);

	/* 🔑 根据物理换算关系：实际电压(V) = (精度比例 mV/LSB * 原始ADC数值) / 1000 */
	dev->act = (dev->scale * dev->raw) / 1000.f;
	return ret;
}

/*
 * @description		: main主程序
 * @param - argc 	: argv数组元素个数
 * @param - argv 	: 具体参数
 * @return 			: 0 成功; 其他 失败
 */
int main(int argc, char *argv[])
{
	int ret = 0;

	if (argc != 1) {
		printf("Error Usage!\r\n");
		return -1;
	}

	/* 每隔 100ms 循环获取一次电压数据并打印输出 */
	while (1) {
		ret = adc_read(&imx6ulladc);
		if(ret == 0) { 			/* 数据读取且换算成功 */
			printf("ADC原始值：%d，电压值：%.3fV\r\n", imx6ulladc.raw, imx6ulladc.act);
		}
		usleep(100000); /* 延迟 100ms (100000微秒) */
	}
	return 0;
}