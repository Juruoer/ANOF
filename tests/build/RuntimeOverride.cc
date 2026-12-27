// 为启动检查模拟过旧的 SQLite 运行库，不修改实际安装的依赖。

// 仅供子进程启动前加载的故障注入，不接触真实实例。
extern "C" int sqlite3_libversion_number() { return 3051002; }
