# 思澈硬件适配层

共享代码通过 `lib/bobo-hal/include` 中的接口访问平台。接口来自 [`app/fwsrc.lock`](../app/fwsrc.lock) 锁定的 `bobo-firmware`；[构建入口](../tools/build-unified.ps1) 将源码导出到独立工作目录，无需历史开发分支或手工生成快照。

[`SConscript`](SConscript) 将共享接口、[板侧补充头文件](include/)和 [RT-Thread 后端](sifli/) 一起编译。任务、时钟、内存、显示、文件系统和电源的实际行为由本板实现；不要把乐鑫的引脚、唤醒原因或关断时序直接移植到这里。构建还从锁定的厂商 SDK 读取电池参考曲线。

影响上层阅读器或界面行为的改动应优先改共享固件，再更新板仓锁。输入、存储和 OTA 的主机测试及上板验证边界见[贡献指南](../CONTRIBUTING.md)。
