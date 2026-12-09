# i.MX6ULL Linux 驱动实践

基于野火 i.MX6ULL S1 Pro（Cortex-A7 / Linux 4.19.35 / Debian 10），从零实现的字符设备、I2C 传感器、IIO 三类驱动。

## 目录

| 目录 | 内容 | 关键技术 |
|---|---|---|
| myled/ | LED 字符设备（最简） | cdev、file_operations |
| mykey/ | 按键中断驱动 | request_irq、去抖 |
| my595/ | 74HC595 移位寄存器 | GPIO 位操作 |
| myboard/ | 综合字符设备 | ioctl/poll、input 子系统、手势识别、软件 PWM |
| mpu6050/ | I2C 六轴传感器 | regmap、14 字节块读、零偏校准 |
| myiio/ | IIO 完整驱动 | channel/buffer/trigger、可调采样率、实时可视化 |
| i2cscan/ | I2C 设备扫描工具 | i2c-dev |

## 实测数据

- IIO 连续采样：4816 字节 / 3 秒（100Hz，4 通道 × 16 字节）
- 采样率：200Hz 无丢包、300Hz 达成率 99%、500Hz 以上受 I2C 400kHz 带宽限制
- 软件 PWM：200Hz 中断、100 级亮度

## 踩过的坑

1. 漏调 iio_trigger_notify_done → 读到 0 字节。trigger 的 test_and_set_bit 闸门被预填充那次锁死，后续触发全丢弃，dmesg 无报错。
2. buffer/enable 报 -EINVAL：scan_elements 下没有任何通道启用。
3. rmmod 报 in use：buffer 开着时 IIO 持有模块引用。
4. 同一份 dtbo 换板子零改动可用：__fixups__ 存 label 字符串，加载时按 __symbols__ 解析。
