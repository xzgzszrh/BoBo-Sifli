# 思澈上的 Lua 宿主与灰阶画布

此目录保留来自 BoBoOS 固件、为思澈板修改过的少量源码。`apps/lua/LuaHostSession.*` 将会话对接到本板的任务、内存、文件系统和显示接口；`apps/lua/Gray4LuaCanvas.*` 实现 4 位灰阶画布。原始来源见各文件头。

[本目录的 SConscript](SConscript) 编译本地适配文件，从 `BOBO_PINNED_SOURCE` 读取配套头文件。Lua VM、BoboLua 核心以及共用应用源码来自 [`app/fwsrc.lock`](../app/fwsrc.lock) 锁定的共享固件；不要把它们再复制到这里。测试轻应用、字体和图标的输入见[构建说明](../README.md)和[许可清单](../NOTICE.md)。
